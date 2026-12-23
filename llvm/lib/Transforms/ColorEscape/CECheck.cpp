//===- CECheck.cpp - colors: escape checks, metadata, formals, allocas -===//

#include "Goc/Internal/ColorEscape.h"

#include "llvm/IR/DebugInfo.h"

using namespace llvm;

namespace goc::ce {

// Where to point for I. An alloca carries no location of its own: use its
// variable's declaration (-g), or the first use that has one.
static DebugLoc sourceLoc(Instruction *I) {
  if (!I)
    return {};
  if (!isa<AllocaInst>(I))
    return I->getDebugLoc();
  for (DbgDeclareInst *D : findDbgDeclares(I))
    return D->getDebugLoc();
  for (DbgVariableRecord *R : findDVRDeclares(I))
    return R->getDebugLoc();
  DebugLoc First;
  for (User *U : I->users())
    if (auto *UI = dyn_cast<Instruction>(U))
      if (const DebugLoc &L = UI->getDebugLoc())
        if (L.getLine() && (!First || std::make_pair(L.getLine(), L.getCol()) <
                                          std::make_pair(First.getLine(), First.getCol())))
          First = L;
  return First;
}

void ColorEscapeState::error(Instruction *I, const Twine &T) {
  Diags.push_back({T.str(), I});
  ++ErrorCount;
  DebugLoc L = sourceLoc(I);
  if (L && L.getLine())
    errs() << L->getFilename() << ":" << L.getLine() << ":" << L.getCol()
           << ": error: " << T << "\n";
  else
    errs() << "goc-color-escape: error: " << T << "\n";
  if (I) {
    errs() << "  at: ";
    I->print(errs());
    errs() << "\n";
    if (I->getFunction())
      errs() << "  in function '" << I->getFunction()->getName() << "'\n";
  }
}

// Whether V may be the address of a local of its own function, or a value
// declared (or decoded to) sptr, followed through the pointer slots of -O0
// code. A pointer read from anywhere else, such as a field of a struct held
// in a local, is not one: the shadow stack has moved every local whose
// address was stored away (CEShadowClassify.cpp).
static bool returnsStackPointer(Value *V, ColorEscapeState &S, DenseSet<Value *> &Seen) {
  V = V->stripPointerCasts();
  if (isa<AllocaInst>(V))
    return true;
  if (!Seen.insert(V).second)
    return false;
  if (S.info(V).Declared == Color::SPtr)
    return true;
  if (auto *CB = dyn_cast<CallBase>(V)) {
    Function *Callee = CB->getCalledFunction();
    return Callee && (isUptrAsSptr(Callee->getName()) || isUptrDecode(Callee->getName()));
  }
  if (auto *GEP = dyn_cast<GEPOperator>(V))
    return returnsStackPointer(GEP->getPointerOperand(), S, Seen);
  if (auto *Sel = dyn_cast<SelectInst>(V))
    return returnsStackPointer(Sel->getTrueValue(), S, Seen) ||
           returnsStackPointer(Sel->getFalseValue(), S, Seen);
  if (auto *Phi = dyn_cast<PHINode>(V))
    return any_of(Phi->incoming_values(),
                  [&](Value *In) { return returnsStackPointer(In, S, Seen); });
  auto *LI = dyn_cast<LoadInst>(V);
  auto *Slot = LI ? dyn_cast<AllocaInst>(LI->getPointerOperand()->stripPointerCasts()) : nullptr;
  if (!Slot || !Slot->getAllocatedType()->isPointerTy())
    return false;
  return any_of(Slot->users(), [&](User *U) {
    auto *Store = dyn_cast<StoreInst>(U);
    return Store && Store->getPointerOperand() == Slot &&
           returnsStackPointer(Store->getValueOperand(), S, Seen);
  });
}

void checkEscapesAndMix(Function &F, ColorEscapeState &S) {
  for (Instruction &I : instructions(F)) {
    if (auto *SI = dyn_cast<StoreInst>(&I)) {
      Value *Val = SI->getValueOperand();
      Value *Dest = SI->getPointerOperand();
      if (!Val->getType()->isPointerTy())
        continue;

      Color Eff = S.effective(Val);
      auto &VI = S.info(Val);

      // Resolve dest field annotation.
      Color DestField = Color::None;
      Value *AnnotDest = Dest;
      if (auto *II = dyn_cast<IntrinsicInst>(Dest)) {
        if (II->getIntrinsicID() == Intrinsic::ptr_annotation) {
          DestField =
              parseColorToken(annotationString(II->getArgOperand(1)));
          AnnotDest = II;
        }
      }
      Value *DestBase = Dest->stripPointerCasts();
      if (auto *II = dyn_cast<IntrinsicInst>(Dest))
        if (II->getIntrinsicID() == Intrinsic::ptr_annotation)
          DestBase = II->getArgOperand(0)->stripPointerCasts();
      auto SlotIt = S.SlotColor.find(DestBase);
      if (SlotIt != S.SlotColor.end())
        DestField = SlotIt->second;

      bool DestStack = isStackDest(Dest, S);
      bool EscDest = isEscapingDest(Dest, S);
      bool NullVal = isa<ConstantPointerNull>(Val) || isa<UndefValue>(Val);

      // Go memory (a gptr, or a field of one): the collector reads every
      // pointer word there. A stack pointer would not be adjusted when the
      // stack moves, and an encoded uptr is not a pointer at all.
      if (!NullVal && goHeapAddress(Dest, S)) {
        bool StackLike =
            Eff == Color::SPtr || VI.Declared == Color::SPtr ||
            (VI.StackProv && !VI.EncodedUPtr && !VI.GoHeapProv &&
             Eff != Color::CPtr && Eff != Color::GPtr && Eff != Color::UPtr);
        if (StackLike || Eff == Color::UPtr || VI.EncodedUPtr) {
          S.error(&I, Twine(StackLike ? "a stack pointer" : "a uptr") +
                          " cannot be stored into Go memory (a gptr target): "
                          "only gptr, cptr or NULL (docs/language.md §3.5)");
          continue;
        }
      }

      // Refine Auto at store edge.
      if (Eff == Color::Auto || VI.Declared == Color::Auto ||
          VI.Declared == Color::None) {
        if (VI.StackProv && !VI.EncodedUPtr && !VI.GoHeapProv) {
          if (EscDest && !DestStack) {
            // Must have been uptr from the start — raw stack store to heap.
            Eff = Color::SPtr; // treat as nailed sptr for error path
            VI.Refined = Color::SPtr;
          } else if (DestStack) {
            VI.Refined = Color::SPtr;
            Eff = Color::SPtr;
          }
        } else if (VI.GoHeapProv) {
          VI.Refined = Color::GPtr;
          Eff = Color::GPtr;
        } else if (VI.HeapProv && !VI.StackProv) {
          VI.Refined = Color::CPtr;
          Eff = Color::CPtr;
        } else if (VI.EncodedUPtr) {
          VI.Refined = Color::UPtr;
          Eff = Color::UPtr;
        }
      }

      // gptr must not mix into cptr/sptr/uptr/auto slots.
      if (Eff == Color::GPtr || VI.GoHeapProv) {
        if (DestField == Color::CPtr || DestField == Color::SPtr ||
            DestField == Color::UPtr || DestField == Color::Auto) {
          S.error(&I,
                  "gptr cannot be stored into a " + Twine(colorName(DestField)) +
                      " field/slot (no implicit convert between Go-heap and "
                      "C/stack pointer colors)");
        }
        // Also: storing gptr into unannotated non-gptr global/cptr-ish
        if (DestField == Color::None && EscDest && !DestStack &&
            !goHeapAddress(Dest, S))
          S.error(&I, "gptr cannot be stored into an uncolored heap/global "
                      "slot; declare a gptr destination (no implicit "
                      "convert to cptr/auto)");
      }
      if (!NullVal && !S.AdoptedGptrSlots.count(DestBase) &&
          (Eff == Color::CPtr || Eff == Color::SPtr || Eff == Color::UPtr ||
           Eff == Color::Auto) &&
          DestField == Color::GPtr) {
        S.error(&I, Twine(colorName(Eff)) +
                        " cannot be stored into a gptr field/slot (no "
                        "implicit convert)");
      }

      // Dest expects uptr → value must be uptr / encoded.
      if (DestField == Color::UPtr && Eff != Color::UPtr && !VI.EncodedUPtr) {
        S.error(&I, "uptr field requires an encoded uptr value (use "
                    "goc_uptr_from_sptr / goc_uptr_from_cptr); refusing silent "
                    "sptr→uptr promote");
      }

      // Core escape rule: sptr / raw stack absolute must not enter heap.
      bool IsSPtrLike =
          (Eff == Color::SPtr) ||
          (VI.Declared == Color::SPtr) ||
          (VI.StackProv && !VI.EncodedUPtr && Eff != Color::UPtr &&
           Eff != Color::CPtr && Eff != Color::GPtr);

      // Under the shadow stack every local whose address escapes has moved
      // off the goroutine stack (CEShadowClassify.cpp is the escape
      // analysis), so a "maybe stack" value is a pointer the color flow
      // cannot follow, such as one read out of a va_list. Only a value that
      // names a local still on the stack is an error.
      if (IsSPtrLike && VI.Declared != Color::SPtr) {
        DenseSet<Value *> Seen, Borrowed;
        IsSPtrLike = mayDirectlyNameStack(Val, Seen) ||
                     borrowedFromStackFormal(Val, S, Borrowed, false);
      }
      if (IsSPtrLike && EscDest && !DestStack) {
        S.error(&I, "sptr escape: a goroutine stack address cannot be kept "
                    "in heap or global memory; the shadow stack moves only "
                    "C locals (docs/design/shadow-stack.md §9): copy the "
                    "object, or pass heap memory from Go");
        VI.Escapes = true;
      }

      // Explicit sptr annotation nailed then escape — always error (even if
      // somehow encoded missing).
      if (VI.Declared == Color::SPtr && EscDest && !DestStack &&
          !VI.EncodedUPtr) {
        // already errored above; ensure refined stays sptr
        VI.Refined = Color::SPtr;
      }

      (void)AnnotDest;
      continue;
    }

    if (auto *RI = dyn_cast<ReturnInst>(&I)) {
      Value *V = RI->getReturnValue();
      if (!V || !V->getType()->isPointerTy())
        continue;
      Color Eff = S.effective(V);
      auto &VI = S.info(V);
      bool IsSPtrLike =
          (Eff == Color::SPtr) || (VI.Declared == Color::SPtr) ||
          (VI.StackProv && !VI.EncodedUPtr && Eff != Color::UPtr);
      DenseSet<Value *> Seen, Borrowed;
      if (IsSPtrLike && !isUptrRuntimeReturn(F.getName()) &&
          returnsStackPointer(V, S, Seen) &&
          !borrowedFromStackFormal(V, S, Borrowed)) {
        S.error(RI,
                "sptr escape: returning a stack pointer is forbidden; use "
                "uptr encoding or keep the pointer on-stack (no automatic "
                "promote to uptr)");
      }
      continue;
    }

    // Call args: if callee is known to sink to heap globals — conservative
    // check for gptr/cptr mix on annotated params is limited.
    if (auto *CB = dyn_cast<CallBase>(&I)) {
      Function *Callee = CB->getCalledFunction();
      if (!Callee || isAnnotationIntrinsic(Callee))
        continue;
      StringRef N = Callee->getName();
      // Passing gptr to goc_uptr_from_sptr etc. is wrong.
      if (isUptrFromSptr(N) || isUptrFromCptr(N) || isUptrFromPtr(N)) {
        Value *Arg = CB->getArgOperand(0);
        auto &AI = S.info(Arg);
        if (AI.GoHeapProv || S.effective(Arg) == Color::GPtr) {
          S.error(&I, "gptr cannot be passed to " + Twine(N) +
                          " (gptr is a separate track)");
        }
      }
    }
  }
}

// A local whose color is only the TU default (cptr under goc's default) and
// that is assigned a Go pointer becomes a gptr slot: a frame-map root. Clang
// makes such slots itself (the %retval of a function returning gptr(T) with
// several returns). The slot may hold other pointers too; reporting a C
// pointer as a root is harmless. Returns the number of slots adopted.
unsigned adoptGptrDefaultSlots(Module &M, ColorEscapeState &S) {
  unsigned N = 0;
  for (Function &F : M)
    for (Instruction &I : instructions(F)) {
      auto *SI = dyn_cast<StoreInst>(&I);
      if (!SI || !SI->getValueOperand()->getType()->isPointerTy())
        continue;
      auto *Slot = dyn_cast<AllocaInst>(SI->getPointerOperand()->stripPointerCasts());
      if (!Slot || !S.DefaultColoredSlots.count(Slot) ||
          S.AdoptedGptrSlots.count(Slot))
        continue;
      Value *Val = SI->getValueOperand();
      auto It = S.Info.find(Val);
      if (It == S.Info.end() ||
          !(It->second.GoHeapProv || S.effective(Val) == Color::GPtr))
        continue;
      S.AdoptedGptrSlots.insert(Slot);
      S.SlotColor[Slot] = Color::GPtr;
      auto &PI = S.info(Slot);
      PI.Declared = Color::GPtr;
      PI.Refined = Color::GPtr;
      applyColorProv(PI, Color::GPtr);
      ++N;
    }
  return N;
}

void attachMetadata(Module &M, ColorEscapeState &S) {
  LLVMContext &Ctx = M.getContext();
  auto getMD = [&](Color C) -> MDNode * {
    return MDNode::get(Ctx, {MDString::get(Ctx, colorName(C))});
  };

  // Module-level schema note.
  M.addModuleFlag(Module::Warning, "goc.color.schema",
                  MDString::get(Ctx, "annotate+!goc.color;v0.2.2"));

  for (auto &KV : S.Info) {
    Value *V = KV.first;
    Color C = S.effective(V);
    if (C == Color::None || C == Color::Auto) {
      if (KV.second.StackProv && !KV.second.EncodedUPtr)
        C = Color::SPtr;
      else if (KV.second.EncodedUPtr)
        C = Color::UPtr;
      else if (KV.second.GoHeapProv)
        C = Color::GPtr;
      else if (KV.second.HeapProv)
        C = Color::CPtr;
      else if (C == Color::Auto) {
        // leave auto
      } else
        continue;
    }
    // goc-stackmap roots a gptr parameter for the whole call: the Go caller
    // need not keep the object alive (runtime.KeepAlive) while C runs.
    if (auto *A = dyn_cast<Argument>(V)) {
      if (C == Color::GPtr && A->getType()->isPointerTy())
        A->getParent()->addParamAttr(A->getArgNo(),
                                     Attribute::get(Ctx, "goc.gptr"));
      // The optimizer may drop !goc.color from a load of the parameter's slot;
      // goc-stackmap starts from this attribute instead.
      if (C == Color::SPtr && A->getType()->isPointerTy())
        A->getParent()->addParamAttr(A->getArgNo(),
                                     Attribute::get(Ctx, "goc.sptr"));
      continue;
    }
    if (auto *I = dyn_cast<Instruction>(V)) {
      // Only pointer-typed results (or void calls that produce encoded ptrs).
      if (!I->getType()->isPointerTy() && !isa<CallBase>(I))
        continue;
      if (!I->getType()->isPointerTy() && isa<CallBase>(I)) {
        // Keep metadata on annotation intrinsics / builders only if ptr-typed.
        continue;
      }
      I->setMetadata("goc.color", getMD(C));
      if (KV.second.StackProv)
        I->setMetadata("goc.prov",
                       MDNode::get(Ctx, {MDString::get(Ctx, "stack")}));
      else if (KV.second.GoHeapProv)
        I->setMetadata("goc.prov",
                       MDNode::get(Ctx, {MDString::get(Ctx, "goheap")}));
      else if (KV.second.HeapProv)
        I->setMetadata("goc.prov",
                       MDNode::get(Ctx, {MDString::get(Ctx, "cheap")}));
      if (KV.second.EncodedUPtr)
        I->setMetadata("goc.uptr_encoded",
                       MDNode::get(Ctx, {MDString::get(Ctx, "1")}));
    }
  }

  // Also tag annotated allocas/slots.
  for (auto &KV : S.SlotColor) {
    if (auto *I = dyn_cast<Instruction>(KV.first))
      I->setMetadata("goc.color", getMD(KV.second));
    else if (auto *G = dyn_cast<GlobalVariable>(KV.first)) {
      // Globals cannot take inst metadata; use named md attachment via
      // !goc.global.colors later if needed. Skip.
      (void)G;
    }
  }
}

// Whether Actual is null or a stack address wherever it comes from, given
// that the Candidates are. If From is set, a local or a formal in *From is
// needed as well: null alone is not an address.
bool provenStackActual(Value *Actual, const DenseSet<const Argument *> &Candidates,
                       const DenseSet<const Argument *> *From) {
  SmallVector<Value *, 8> Work{Actual};
  DenseSet<Value *> Seen;
  bool HasOrigin = false;
  while (!Work.empty()) {
    Value *V = Work.pop_back_val()->stripPointerCasts();
    if (!Seen.insert(V).second)
      continue;
    if (isa<ConstantPointerNull>(V) || isa<AllocaInst>(V)) {
      HasOrigin |= !From || isa<AllocaInst>(V);
      continue;
    }
    if (auto *A = dyn_cast<Argument>(V)) {
      if (!Candidates.count(A))
        return false;
      HasOrigin |= !From || From->count(A);
      continue;
    }
    if (auto *GEP = dyn_cast<GEPOperator>(V)) {
      Work.push_back(GEP->getPointerOperand());
      continue;
    }
    if (auto *LI = dyn_cast<LoadInst>(V)) {
      auto *Slot = dyn_cast<AllocaInst>(LI->getPointerOperand()->stripPointerCasts());
      if (!Slot)
        return false;
      bool HasStore = false;
      for (User *U : Slot->users())
        if (auto *S = dyn_cast<StoreInst>(U))
          if (S->getPointerOperand() == Slot) {
            HasStore = true;
            Work.push_back(S->getValueOperand());
          }
      if (!HasStore)
        return false;
      continue;
    }
    if (auto *Sel = dyn_cast<SelectInst>(V)) {
      Work.push_back(Sel->getTrueValue());
      Work.push_back(Sel->getFalseValue());
      continue;
    }
    if (auto *Phi = dyn_cast<PHINode>(V)) {
      for (Value *In : Phi->incoming_values())
        Work.push_back(In);
      continue;
    }
    return false;
  }
  return HasOrigin;
}

// A file-local function with no address-taken uses and only stack-alloca
// actual arguments has a stack-only formal. Unlike a generic T* parameter,
// dereferencing it is a stack destination (e.g. dtoa_malloc(&mptr),
// js_inner_module_linking(&stack_top)). Recursive forwarding preserves this
// proof; unknown or external callsites keep the regular cptr default.
void proveStackOnlyFormals(Module &M, ColorEscapeState &S) {
  DenseMap<Function *, SmallVector<CallBase *, 8>> Callers;
  SmallVector<Argument *, 32> Candidates;
  for (Function &F : M) {
    if (F.isDeclaration() || !F.hasLocalLinkage())
      continue;
    SmallVector<CallBase *, 8> Calls;
    bool AddressTaken = false;
    for (User *U : F.users()) {
      auto *CB = dyn_cast<CallBase>(U);
      if (!CB || CB->getCalledFunction() != &F) {
        AddressTaken = true;
        break;
      }
      Calls.push_back(CB);
    }
    if (AddressTaken || Calls.empty())
      continue;
    Callers[&F] = std::move(Calls);
    for (Argument &A : F.args()) {
      if (!A.getType()->isPointerTy() ||
          (S.info(&A).Declared != Color::None &&
           S.info(&A).Declared != Color::Auto))
        continue;
      Candidates.push_back(&A);
      S.StackOnlyFormals.insert(&A);
    }
  }
  bool Changed;
  do {
    Changed = false;
    for (Argument *A : Candidates) {
      if (!S.StackOnlyFormals.count(A))
        continue;
      for (CallBase *CB : Callers[A->getParent()]) {
        if (A->getArgNo() >= CB->arg_size() ||
            !provenStackActual(CB->getArgOperand(A->getArgNo()),
                               S.StackOnlyFormals)) {
          S.StackOnlyFormals.erase(A);
          Changed = true;
          break;
        }
      }
    }
  } while (Changed);
  // A formal that is only ever null (unique_ptr::reset() of a destructor, in
  // a file that never calls reset(p)) holds no stack address. What it is
  // stored to is no escape.
  DenseSet<const Argument *> Fed;
  do {
    Changed = false;
    for (Argument *A : Candidates)
      if (S.StackOnlyFormals.count(A) && !Fed.count(A) &&
          any_of(Callers[A->getParent()], [&](CallBase *CB) {
            return provenStackActual(CB->getArgOperand(A->getArgNo()), S.StackOnlyFormals, &Fed);
          }))
        Changed |= Fed.insert(A).second;
  } while (Changed);
  S.StackOnlyFormals = std::move(Fed);
  for (Argument *A : Candidates)
    if (S.StackOnlyFormals.count(A)) {
      auto &PI = S.info(A);
      PI.Refined = Color::SPtr;
      PI.StackProv = true;
      PI.HeapProv = false;
    }
}

// Bulk coloring for large unannotated codebases (e.g. quickjs-ng): treat
// ordinary unannotated pointer slots/formals as the given color. Proven
// stack-only formals and their spill slots retain their source provenance.
// Explicit annotations (goc_sptr/uptr/gptr/...) still win.
void applyDefaultPtrColor(Module &M, ColorEscapeState &S) {
  Color C = parseColorToken(DefaultPtrColor);
  if (C == Color::None || C == Color::Auto)
    return;
  auto apply = [&](Value *V, PtrInfo &PI) {
    if (PI.Declared != Color::None && PI.Declared != Color::Auto)
      return;
    PI.Declared = C;
    if (PI.Refined == Color::None || PI.Refined == Color::Auto)
      PI.Refined = C;
    switch (C) {
    case Color::CPtr:
      PI.HeapProv = true;
      break;
    case Color::SPtr:
      PI.StackProv = true;
      break;
    case Color::GPtr:
      PI.GoHeapProv = true;
      break;
    case Color::UPtr:
      PI.EncodedUPtr = true;
      break;
    default:
      break;
    }
    S.SlotColor[V] = C;
    S.DefaultColoredSlots.insert(V);
  };
  for (Function &F : M) {
    if (F.isDeclaration())
      continue;
    DenseSet<AllocaInst *> stackFormalSlots;
    for (Instruction &I : F.getEntryBlock())
      if (auto *SI = dyn_cast<StoreInst>(&I))
        if (auto *A = dyn_cast<Argument>(SI->getValueOperand()))
          if (S.StackOnlyFormals.count(A))
            if (auto *AI = dyn_cast<AllocaInst>(SI->getPointerOperand()->stripPointerCasts()))
              stackFormalSlots.insert(AI);
    for (Instruction &I : instructions(F))
      if (auto *AI = dyn_cast<AllocaInst>(&I))
        if (AI->getAllocatedType()->isPointerTy() && !stackFormalSlots.count(AI))
          apply(AI, S.info(AI));
    for (Argument &A : F.args())
      if (A.getType()->isPointerTy() && !S.StackOnlyFormals.count(&A))
        apply(&A, S.info(&A));
  }
  errs() << "goc-color-escape: default-ptr-color=" << DefaultPtrColor << "\n";
}

// Go's pcsp table cannot describe an arbitrary change to SP in the middle of
// a C frame. Lower C alloca(size) and VLAs to a per-invocation scoped
// allocation before coloring, so the result is a cptr and nested calls can
// grow the g stack. As with C alloca, repeated executions stay allocated
// until function return; a VLA's scope (clang's stacksave / stackrestore
// pair) becomes goc_dynsave / goc_dynrestore on the same scope, so a VLA in
// a loop is released every iteration.
unsigned lowerDynamicAllocas(Module &M) {
  LLVMContext &Ctx = M.getContext();
  const DataLayout &DL = M.getDataLayout();
  Type *Ptr = PointerType::getUnqual(Ctx);
  Type *SizeTy = Type::getInt64Ty(Ctx);
  unsigned Count = 0;
  for (Function &F : M) {
    if (F.isDeclaration())
      continue;
    SmallVector<AllocaInst *, 8> Dynamic;
    SmallVector<ReturnInst *, 8> Returns;
    SmallVector<IntrinsicInst *, 8> Saves, Restores;
    bool NonlocalExit = false;
    for (Instruction &I : instructions(F)) {
      if (auto *AI = dyn_cast<AllocaInst>(&I)) {
        if (!AI->isStaticAlloca())
          Dynamic.push_back(AI);
      } else if (auto *RI = dyn_cast<ReturnInst>(&I)) {
        Returns.push_back(RI);
      } else if (auto *II = dyn_cast<IntrinsicInst>(&I)) {
        if (II->getIntrinsicID() == Intrinsic::stacksave)
          Saves.push_back(II);
        else if (II->getIntrinsicID() == Intrinsic::stackrestore)
          Restores.push_back(II);
      } else if (isa<ResumeInst>(I) || isa<CleanupReturnInst>(I) ||
                 isa<CatchReturnInst>(I) || isa<InvokeInst>(I)) {
        NonlocalExit = true;
      }
    }
    if (Dynamic.empty() && Saves.empty() && Restores.empty())
      continue;
    if (NonlocalExit)
      report_fatal_error(Twine("goc: unsupported dynamic alloca lifetime in ") + F.getName());
    for (AllocaInst *AI : Dynamic)
      if (!AI->getAllocatedType()->isSized() ||
          DL.getTypeAllocSize(AI->getAllocatedType()).isScalable() ||
          !AI->getArraySize()->getType()->isIntegerTy() ||
          AI->getArraySize()->getType()->getIntegerBitWidth() > 64)
        report_fatal_error(Twine("goc: unsupported dynamic alloca element/alignment in ") + F.getName());
    FunctionCallee Allocate = M.getOrInsertFunction(
        "goc_dynalloc", FunctionType::get(Ptr, {SizeTy, Ptr}, false));
    FunctionCallee Release = M.getOrInsertFunction(
        "goc_dynrelease", FunctionType::get(Type::getVoidTy(Ctx), {Ptr}, false));
    IRBuilder<> Entry(&*F.getEntryBlock().getFirstInsertionPt());
    auto *Head = Entry.CreateAlloca(Ptr, nullptr, "goc.dynalloc.head");
    // CEShadow.cpp finds the scope by this tag (value names may be dropped).
    Head->setMetadata("goc.dynscope", MDNode::get(Ctx, {}));
    Entry.CreateStore(ConstantPointerNull::get(cast<PointerType>(Ptr)), Head);
    for (AllocaInst *AI : Dynamic) {
      IRBuilder<> B(AI);
      // count * sizeof(T). An overflow becomes ~0, which goc_dynalloc
      // refuses (FATAL "dynamic alloca size overflow") like any size past
      // 2^64-16.
      Value *Bytes = B.CreateZExtOrTrunc(AI->getArraySize(), SizeTy);
      uint64_t Elem = DL.getTypeAllocSize(AI->getAllocatedType()).getFixedValue();
      if (Elem != 1) {
        Value *Mul = B.CreateBinaryIntrinsic(Intrinsic::umul_with_overflow, Bytes,
                                             ConstantInt::get(SizeTy, Elem));
        Bytes = B.CreateSelect(B.CreateExtractValue(Mul, 1),
                               ConstantInt::getAllOnesValue(SizeTy),
                               B.CreateExtractValue(Mul, 0));
      }
      // goc_dynalloc returns 16-byte aligned storage. A larger alignment
      // asks for Align - 16 more bytes and rounds the result up.
      uint64_t Align = AI->getAlign().value();
      if (Align > 16) {
        Value *Add = B.CreateBinaryIntrinsic(Intrinsic::uadd_with_overflow, Bytes,
                                             ConstantInt::get(SizeTy, Align - 16));
        Bytes = B.CreateSelect(B.CreateExtractValue(Add, 1),
                               ConstantInt::getAllOnesValue(SizeTy),
                               B.CreateExtractValue(Add, 0));
      }
      Value *Storage = B.CreateCall(Allocate, {Bytes, Head}, "goc.dynalloc");
      if (Align > 16) {
        Value *Pad = B.CreateAnd(B.CreateNeg(B.CreatePtrToInt(Storage, SizeTy)),
                                 ConstantInt::get(SizeTy, Align - 1));
        Storage = B.CreateGEP(B.getInt8Ty(), Storage, Pad, "goc.dynalloc.aligned");
      }
      AI->replaceAllUsesWith(Storage);
      AI->eraseFromParent();
      ++Count;
    }
    if (!Saves.empty() || !Restores.empty()) {
      FunctionCallee Save = M.getOrInsertFunction(
          "goc_dynsave", FunctionType::get(Ptr, {Ptr}, false));
      FunctionCallee Restore = M.getOrInsertFunction(
          "goc_dynrestore", FunctionType::get(Type::getVoidTy(Ctx), {Ptr, Ptr}, false));
      for (IntrinsicInst *II : Saves) {
        IRBuilder<> B(II);
        auto *Mark = B.CreateCall(Save, {Head}, "goc.dynsave");
        II->replaceAllUsesWith(Mark);
        II->eraseFromParent();
      }
      for (IntrinsicInst *II : Restores) {
        IRBuilder<> B(II);
        B.CreateCall(Restore, {Head, II->getArgOperand(0)});
        II->eraseFromParent();
      }
    }
    for (ReturnInst *RI : Returns) {
      IRBuilder<> B(RI);
      B.CreateCall(Release, {Head});
    }
  }
  return Count;
}

} // namespace goc::ce
