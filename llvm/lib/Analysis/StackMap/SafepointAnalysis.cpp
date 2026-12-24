//===- SafepointAnalysis.cpp - stack maps: safepoints and stack addresses ---===//
//
// Read-only queries the stack-map passes share: which calls are safepoints,
// which values are stack addresses or frame addresses, and the uses of a
// value that lie across a safepoint. ArgumentWords.cpp has the stack arguments.
//===----------------------------------------------------------------------===//

#include "Goc/Internal/StackMap.h"

using namespace llvm;

namespace goc::sm {


// The in-tree Sema pass attaches !goc.color !N to values, where !N is a node
// holding the color name ("sptr" / "cptr" / "uptr").
bool isSptrColored(const Instruction &I) {
  const MDNode *M = I.getMetadata("goc.color");
  if (!M || M->getNumOperands() != 1)
    return false;
  const auto *S = dyn_cast<MDString>(M->getOperand(0));
  return S && S->getString() == "sptr";
}

// A Go pointer (gptr) the color pass proved: a frame-map root so the
// collector keeps the object alive while C holds it. Go's heap does not
// move, so unlike an sptr it is never adjusted.
bool isGptrColored(const Instruction &I) {
  const MDNode *M = I.getMetadata("goc.color");
  if (!M || M->getNumOperands() != 1)
    return false;
  const auto *S = dyn_cast<MDString>(M->getOperand(0));
  return S && S->getString() == "gptr";
}

bool isNonSafepointIntrinsic(const CallBase &CB) {
  const Function *F = CB.getCalledFunction();
  if (!F)
    return false;
  switch (F->getIntrinsicID()) {
  case Intrinsic::experimental_stackmap:
  case Intrinsic::var_annotation:
  case Intrinsic::ptr_annotation:
  case Intrinsic::annotation:
  case Intrinsic::lifetime_start:
  case Intrinsic::lifetime_end:
  case Intrinsic::experimental_noalias_scope_decl:
  case Intrinsic::sideeffect:
  case Intrinsic::donothing:
    return true; // these do not lower to machine CALL instructions
  default:
    return false;
  }
}

// A stack aggregate is often referenced through a local T* initialized with
// &aggregate (JSONStringifyContext *jsc = &jsc_s). LLVM's pointer-base helper
// stops at that load; follow one proven local alias to map the *aggregate's*
// word, not the unrelated pointer-variable slot.
AllocaInst *frameAlloca(Value *Address, int64_t &Offset,
                        const DataLayout &DL) {
  Value *Base = GetPointerBaseWithConstantOffset(Address, Offset, DL);
  if (auto *Slot = dyn_cast_or_null<AllocaInst>(Base))
    return Slot;
  auto *LI = dyn_cast_or_null<LoadInst>(Base);
  auto *PointerSlot = LI ? dyn_cast<AllocaInst>(
      LI->getPointerOperand()->stripPointerCasts()) : nullptr;
  if (!PointerSlot || !PointerSlot->getAllocatedType()->isPointerTy())
    return nullptr;
  AllocaInst *Target = nullptr;
  int64_t TargetOffset = 0;
  for (User *U : PointerSlot->users()) {
    auto *S = dyn_cast<StoreInst>(U);
    if (!S || S->getPointerOperand()->stripPointerCasts() != PointerSlot)
      continue;
    Value *V = S->getValueOperand();
    if (isa<ConstantPointerNull>(V))
      continue; // zero before the alias is initialized
    int64_t Off = 0;
    auto *Object = dyn_cast_or_null<AllocaInst>(
        GetPointerBaseWithConstantOffset(V, Off, DL));
    if (!Object || (Target && (Target != Object || TargetOffset != Off)))
      return nullptr;
    Target = Object;
    TargetOffset = Off;
  }
  if (Target)
    Offset += TargetOffset;
  return Target;
}

// An intrinsic that is instructions on x86-64 and arm64, never a call: the
// target's own, and integer and float operations up to 64 bits. Those of
// them that need a library function (fmod, floor without SSE4.1, an i128
// multiplication with overflow) goc-stackmap has written out as calls by now
// (SMLibcalls.cpp), and goc-llc warns about a call the backend still adds.
// Treated as safepoints, they cost a spill and a reload of every stack
// address live across them (a carry in llvm-libc's multiword arithmetic,
// the SSE scans of V8's JSON parser).
bool isInlineIntrinsic(const Function &F) {
  StringRef N = F.getName();
  if (N.starts_with("llvm.x86.") || N.starts_with("llvm.aarch64."))
    return true;
  auto small = [](Type *T) {
    if (T->isVectorTy() && T->getScalarType()->isFloatingPointTy())
      return false; // a vector floor may be a call per element
    T = T->getScalarType();
    if (T->isIntegerTy())
      return T->getIntegerBitWidth() <= 64;
    return T->isFloatTy() || T->isDoubleTy();
  };
  FunctionType *FT = F.getFunctionType();
  Type *R = FT->getReturnType();
  if (auto *ST = dyn_cast<StructType>(R)) { // {iN, i1} of the *.with.overflow
    for (Type *E : ST->elements())
      if (!small(E))
        return false;
  } else if (!R->isVoidTy() && !small(R)) {
    return false;
  }
  for (Type *P : FT->params())
    if (!small(P))
      return false;
  switch (F.getIntrinsicID()) {
  case Intrinsic::uadd_with_overflow: case Intrinsic::sadd_with_overflow:
  case Intrinsic::usub_with_overflow: case Intrinsic::ssub_with_overflow:
  case Intrinsic::umul_with_overflow: case Intrinsic::smul_with_overflow:
  case Intrinsic::uadd_sat: case Intrinsic::sadd_sat:
  case Intrinsic::usub_sat: case Intrinsic::ssub_sat:
  case Intrinsic::ctlz: case Intrinsic::cttz: case Intrinsic::ctpop:
  case Intrinsic::bswap: case Intrinsic::bitreverse:
  case Intrinsic::fshl: case Intrinsic::fshr:
  case Intrinsic::abs: case Intrinsic::smin: case Intrinsic::smax:
  case Intrinsic::umin: case Intrinsic::umax:
  case Intrinsic::expect: case Intrinsic::expect_with_probability:
  case Intrinsic::prefetch: case Intrinsic::is_constant:
  case Intrinsic::fabs: case Intrinsic::copysign: case Intrinsic::sqrt:
  case Intrinsic::minnum: case Intrinsic::maxnum:
  case Intrinsic::minimum: case Intrinsic::maximum:
  case Intrinsic::floor: case Intrinsic::ceil: case Intrinsic::trunc:
  case Intrinsic::rint: case Intrinsic::nearbyint: case Intrinsic::round:
  case Intrinsic::roundeven: case Intrinsic::fma: case Intrinsic::fmuladd:
  case Intrinsic::is_fpclass: case Intrinsic::fptosi_sat: case Intrinsic::fptoui_sat:
  case Intrinsic::vector_reduce_add: case Intrinsic::vector_reduce_and:
  case Intrinsic::vector_reduce_or: case Intrinsic::vector_reduce_xor:
  case Intrinsic::vector_reduce_smax: case Intrinsic::vector_reduce_smin:
  case Intrinsic::vector_reduce_umax: case Intrinsic::vector_reduce_umin:
    return true;
  default:
    return false;
  }
}

bool isSafepoint(const Instruction &I) {
  auto *CB = dyn_cast<CallBase>(&I);
  if (!CB || CB->isDebugOrPseudoInst())
    return false;
  // Inline asm does not call morestack. The frame-address remat is itself
  // inline asm; treating it as a safepoint would spill across the remat.
  if (CB->isInlineAsm())
    return false;
  if (const Function *Callee = CB->getCalledFunction()) {
    switch (Callee->getIntrinsicID()) {
    case Intrinsic::experimental_stackmap:
    case Intrinsic::var_annotation:
    case Intrinsic::ptr_annotation:
    case Intrinsic::annotation:
    case Intrinsic::lifetime_start:
    case Intrinsic::lifetime_end:
    case Intrinsic::experimental_noalias_scope_decl:
    case Intrinsic::sideeffect:
    case Intrinsic::donothing:
    case Intrinsic::assume:
    case Intrinsic::dbg_declare:
    case Intrinsic::dbg_value:
    case Intrinsic::dbg_label:
    case Intrinsic::vastart:
    case Intrinsic::vaend:
    case Intrinsic::vacopy:
    case Intrinsic::invariant_start:
    case Intrinsic::invariant_end:
    case Intrinsic::memcpy_inline: // always expanded in place
    case Intrinsic::memset_inline:
      return false;
    default:
      // memcpy/memset/memmove may become calls after this pass
      if (Callee->isIntrinsic() && isInlineIntrinsic(*Callee))
        return false;
      break;
    }
  }
  return true;
}

bool ignoreUse(const Instruction *User) {
  auto *CB = dyn_cast<CallBase>(User);
  return CB && isNonSafepointIntrinsic(*CB);
}

// True when a stack growth can occur after Def and before UsePoint.
// Cross-block is conservative: a later reload from an adjusted slot is
// equivalent when no growth happened, and required when it did.
bool separatedBySafepoint(const Instruction *Def, const Instruction *UsePoint) {
  if (Def->getParent() != UsePoint->getParent())
    return true;
  if (!Def->comesBefore(UsePoint))
    return true;
  for (const Instruction *I = Def->getNextNode(); I && I != UsePoint;
       I = I->getNextNode())
    if (isSafepoint(*I))
      return true;
  return false;
}

Instruction *usePoint(Use &U) {
  auto *User = cast<Instruction>(U.getUser());
  if (auto *Phi = dyn_cast<PHINode>(User))
    return Phi->getIncomingBlock(U.getOperandNo())->getTerminator();
  return User;
}

std::optional<std::pair<AllocaInst *, int64_t>>
pureFrameAddress(Value *V, const DataLayout &DL) {
  int64_t Off = 0;
  while (V) {
    if (auto *AI = dyn_cast<AllocaInst>(V)) {
      if (!AI->isStaticAlloca())
        return std::nullopt;
      return std::make_pair(AI, Off);
    }
    if (auto *BC = dyn_cast<BitCastInst>(V)) {
      V = BC->getOperand(0);
      continue;
    }
    if (auto *ASC = dyn_cast<AddrSpaceCastInst>(V)) {
      V = ASC->getOperand(0);
      continue;
    }
    auto *GEP = dyn_cast<GetElementPtrInst>(V);
    if (!GEP)
      return std::nullopt;
    APInt Acc(DL.getIndexSizeInBits(GEP->getPointerAddressSpace()), 0);
    if (!GEP->accumulateConstantOffset(DL, Acc))
      return std::nullopt;
    Off += Acc.getSExtValue();
    V = GEP->getPointerOperand();
  }
  return std::nullopt;
}

bool rematerializableFrameAddress(Value *V, const DataLayout &DL) {
  if (pureFrameAddress(V, DL))
    return true;
  Value *Cur = V;
  while (Cur) {
    if (auto *A = dyn_cast<Argument>(Cur))
      return A->hasByValAttr();
    if (auto *BC = dyn_cast<BitCastInst>(Cur)) {
      Cur = BC->getOperand(0);
      continue;
    }
    if (auto *ASC = dyn_cast<AddrSpaceCastInst>(Cur)) {
      Cur = ASC->getOperand(0);
      continue;
    }
    auto *GEP = dyn_cast<GetElementPtrInst>(Cur);
    if (!GEP)
      return false;
    APInt Acc(DL.getIndexSizeInBits(GEP->getPointerAddressSpace()), 0);
    if (!GEP->accumulateConstantOffset(DL, Acc))
      return false;
    Cur = GEP->getPointerOperand();
  }
  return false;
}

// Stack addresses O3 may cache in SSA: static allocas, GEPs of them, and
// loads of frame slots that hold those addresses (JSValue *sp, JSStackFrame
// *sf). A slot is seeded by a store of a known frame address, or by copying
// such a load into another slot. Heap pointers that merely increment
// themselves (bytecode pc) are not seeded and are left alone.
//
// A pointer argument is a stack address when a caller passes an alloca (or
// another such argument). next_token(s) keeps s in RBX across free_token;
// free_token's split stub saves RBX and restores the pre-copy address.
// Computed once per module: a per-function caller walk re-traverses QuickJS
// for every function and does not finish.
bool operandIsKnownStack(const Value *V, const DataLayout &DL,
                         const DenseSet<const Argument *> &Known, unsigned Depth) {
  if (!V || Depth > 4 || !V->getType()->isPointerTy())
    return false;
  if (isa<ConstantPointerNull>(V) || isa<UndefValue>(V))
    return false;
  if (const auto *Phi = dyn_cast<PHINode>(V)) {
    for (const Value *Inc : Phi->incoming_values()) {
      if (isa<ConstantPointerNull>(Inc) || isa<UndefValue>(Inc))
        continue;
      if (operandIsKnownStack(Inc, DL, Known, Depth + 1))
        return true;
    }
    return false;
  }
  if (const auto *Sel = dyn_cast<SelectInst>(V))
    return operandIsKnownStack(Sel->getTrueValue(), DL, Known, Depth + 1) ||
           operandIsKnownStack(Sel->getFalseValue(), DL, Known, Depth + 1);
  int64_t Off = 0;
  const Value *Base = GetPointerBaseWithConstantOffset(V, Off, DL);
  if (!Base)
    return false;
  if (isa<AllocaInst>(Base))
    return true;
  if (const auto *A = dyn_cast<Argument>(Base))
    return Known.count(A);
  // The color of a pointer read from a pointer variable is the variable's. That
  // of a field (s->ctx) says that s is an sptr, not that the field holds a stack
  // address. Taking it for one would make a root of every heap pointer that
  // comes from there, to be read back after every call.
  if (const auto *LI = dyn_cast<LoadInst>(Base)) {
    auto *Var = dyn_cast<AllocaInst>(LI->getPointerOperand());
    return Var && Var->getAllocatedType()->isPointerTy() && isSptrColored(*LI);
  }
  if (const auto *I = dyn_cast<Instruction>(Base))
    return isSptrColored(*I);
  return false;
}

const DenseSet<const Argument *> &stackPointerArguments(const Module &M,
                                                        const DataLayout &DL) {
  static const Module *CachedMod = nullptr;
  static DenseSet<const Argument *> Cached;
  if (CachedMod == &M)
    return Cached;
  Cached.clear();
  CachedMod = &M;
  SmallVector<const Argument *, 64> work;
  auto consider = [&](const CallBase &CB) {
    const Function *Callee = CB.getCalledFunction();
    if (!Callee)
      return;
    unsigned N = std::min(CB.arg_size(), unsigned(Callee->arg_size()));
    for (unsigned i = 0; i < N; ++i) {
      const Argument *A = Callee->getArg(i);
      if (!A->getType()->isPointerTy() || Cached.count(A))
        continue;
      if (!operandIsKnownStack(CB.getArgOperand(i), DL, Cached, 0))
        continue;
      Cached.insert(A);
      work.push_back(A);
    }
  };
  // Parameters whose stack callers no call here need show: one declared sptr
  // (called from Go); the result buffer; and every pointer of a weak function,
  // since the linker may keep this copy of it for another file's callers,
  // which leave a local on the stack when the function does not capture it.
  for (const Function &F : M)
    for (const Argument &A : F.args())
      if (A.getType()->isPointerTy() &&
          (F.getAttributes().hasParamAttr(A.getArgNo(), "goc.sptr") ||
           A.hasStructRetAttr() || (!F.isDeclaration() && F.isWeakForLinker())) &&
          Cached.insert(&A).second)
        work.push_back(&A);
  for (const Function &F : M) {
    if (F.isDeclaration())
      continue;
    for (const Instruction &I : instructions(F))
      if (const auto *CB = dyn_cast<CallBase>(&I))
        consider(*CB);
  }
  while (!work.empty()) {
    const Argument *A = work.pop_back_val();
    const Function *F = A->getParent();
    if (F->isDeclaration())
      continue;
    for (const Instruction &I : instructions(*F))
      if (const auto *CB = dyn_cast<CallBase>(&I))
        consider(*CB);
  }
  return Cached;
}

DenseSet<Value *> stackAddresses(Function &F, const DataLayout &DL, bool OwnOnly) {
  struct SlotInfo {
    bool Seeded = false;
    SmallVector<Value *, 4> Stored;
    SmallVector<LoadInst *, 4> Loads;
  };
  DenseMap<AllocaInst *, DenseMap<int64_t, SlotInfo>> slots;
  auto infoFor = [&](Value *Ptr) -> SlotInfo * {
    int64_t Off = 0;
    auto *AI = dyn_cast<AllocaInst>(GetPointerBaseWithConstantOffset(Ptr, Off, DL));
    if (!AI || !AI->isStaticAlloca())
      return nullptr;
    return &slots[AI][Off];
  };

  for (Instruction &I : instructions(F)) {
    if (auto *S = dyn_cast<StoreInst>(&I)) {
      if (!S->getValueOperand()->getType()->isPointerTy())
        continue;
      if (SlotInfo *Info = infoFor(S->getPointerOperand()))
        Info->Stored.push_back(S->getValueOperand());
    } else if (auto *LI = dyn_cast<LoadInst>(&I)) {
      if (!LI->getType()->isPointerTy())
        continue;
      if (SlotInfo *Info = infoFor(LI->getPointerOperand()))
        Info->Loads.push_back(LI);
    }
  }

  DenseSet<Value *> stack;
  for (Instruction &I : instructions(F))
    if (auto *AI = dyn_cast<AllocaInst>(&I))
      if (AI->isStaticAlloca())
        stack.insert(AI);
  if (!OwnOnly) {
    const DenseSet<const Argument *> &stackArgs =
        stackPointerArguments(*F.getParent(), DL);
    for (Argument &A : F.args())
      if (stackArgs.count(&A))
        stack.insert(&A);
  }

  auto close = [&]() {
    bool Grew = true;
    while (Grew) {
      Grew = false;
      for (Instruction &I : instructions(F)) {
        if (stack.count(&I))
          continue;
        if (auto *GEP = dyn_cast<GetElementPtrInst>(&I)) {
          if (stack.count(GEP->getPointerOperand())) {
            stack.insert(GEP);
            Grew = true;
          }
        } else if (auto *BC = dyn_cast<BitCastInst>(&I)) {
          if (stack.count(BC->getOperand(0))) {
            stack.insert(BC);
            Grew = true;
          }
        } else if (auto *ASC = dyn_cast<AddrSpaceCastInst>(&I)) {
          if (stack.count(ASC->getOperand(0))) {
            stack.insert(ASC);
            Grew = true;
          }
        } else if (auto *Fr = dyn_cast<FreezeInst>(&I)) {
          if (Fr->getType()->isPointerTy() && stack.count(Fr->getOperand(0))) {
            stack.insert(Fr);
            Grew = true;
          }
        } else if (auto *Phi = dyn_cast<PHINode>(&I)) {
          if (!Phi->getType()->isPointerTy())
            continue;
          bool Any = false, All = true;
          for (Value *Inc : Phi->incoming_values()) {
            if (isa<ConstantPointerNull>(Inc) || isa<UndefValue>(Inc))
              continue;
            if (!stack.count(Inc)) {
              All = false;
              break;
            }
            Any = true;
          }
          if (Any && All) {
            stack.insert(Phi);
            Grew = true;
          }
        } else if (auto *Sel = dyn_cast<SelectInst>(&I)) {
          if (!Sel->getType()->isPointerTy())
            continue;
          Value *T = Sel->getTrueValue(), *Fa = Sel->getFalseValue();
          auto known = [&](Value *V) {
            return isa<ConstantPointerNull>(V) || isa<UndefValue>(V) || stack.count(V);
          };
          if (known(T) && known(Fa) && (stack.count(T) || stack.count(Fa))) {
            stack.insert(Sel);
            Grew = true;
          }
        } else if (auto *CB = dyn_cast<CallBase>(&I)) {
          if (!CB->getType()->isPointerTy() || CB->isInlineAsm())
            continue;
          if (CB->getIntrinsicID() == Intrinsic::frameaddress) {
            stack.insert(CB);
            Grew = true;
            continue;
          }
          // A pointer returned by a call that was handed a frame address may
          // point back into this frame: p = pick(&slot), strchr(buf, c). This
          // pass is not interprocedural, so treat the result as frame-derived;
          // otherwise it rides a callee-saved register or spill across a
          // later stack copy and is stale afterwards (test/e2e/retptr).
          // The dynamic-alloca API takes its scope slot (a frame address)
          // and returns pool or heap memory (runtime.md §5).
          if (OwnOnly)
            continue;
          if (Function *Callee = CB->getCalledFunction()) {
            StringRef N = Callee->getName();
            if (N.starts_with("goc.inline.dyn") || N.starts_with("goc_dyn") ||
                N.starts_with("goc_shadow"))
              continue;
          }
          for (Value *Arg : CB->args())
            if (Arg->getType()->isPointerTy() && stack.count(Arg)) {
              stack.insert(CB);
              Grew = true;
              break;
            }
        }
      }
    }
  };

  close();
  bool Progress = true;
  while (Progress) {
    Progress = false;
    for (auto &AIEntry : slots) {
      for (auto &OffEntry : AIEntry.second) {
        if (OffEntry.second.Seeded)
          continue;
        // Do not seed from the color tag alone: every sptr-colored slot,
        // including the bytecode pc, carries goc.frame.words. Seeding those
        // spills heap pointers that do not move. A real frame address stored
        // into the slot (or copied from one that was) is the seed.
        bool Seed = false;
        for (Value *Stored : OffEntry.second.Stored)
          if (!isa<ConstantPointerNull>(Stored) && !isa<UndefValue>(Stored) &&
              stack.count(Stored))
            Seed = true;
        if (!Seed)
          continue;
        OffEntry.second.Seeded = true;
        for (LoadInst *LI : OffEntry.second.Loads)
          if (stack.insert(LI).second)
            Progress = true;
      }
    }
    if (Progress)
      close();
  }
  return stack;
}
} // namespace goc::sm

namespace goc::sm {

// Rewrite Uses of V so a use reads V itself on every safepoint-free path
// from its definition, and a volatile reload of Slot after each safepoint
// that V is live across. The definitions (V at Def, or on entry when Def is
// null, plus the reloads) are joined with SSA PHIs. A safepoint on a cold
// path no longer costs a reload in the hot path, and a use right after the
// save reads the register. The copier adjusts Slot only inside a safepoint,
// so between two safepoints the register and the slot agree.
unsigned rewriteWithSafepointReloads(Function &F, Value *V, Instruction *Def,
                                     AllocaInst *Slot, ArrayRef<Use *> Uses,
                                     StringRef Name) {
  SmallVector<Instruction *, 16> points;
  for (Use *U : Uses)
    points.push_back(usePoint(*U));
  CrossCallLiveness L(Def, points);
  // Definitions per block, in program order. Def's position is its block
  // start for a PHI (the save follows the PHIs).
  DenseMap<BasicBlock *, SmallVector<std::pair<Instruction *, Value *>, 4>> defs;
  BasicBlock *DefBB = Def ? Def->getParent() : &F.getEntryBlock();
  defs[DefBB].push_back({Def, V});
  SmallVector<Instruction *, 16> sites;
  for (Instruction &I : instructions(F))
    // Def itself may be a safepoint (a call returning a stack address); the
    // save after it is the definition, not a reload.
    if (&I != Def && isSafepoint(I) && L.liveAcross(&I))
      sites.push_back(&I);
  unsigned reloads = 0;
  for (Instruction *CB : sites) {
    if (CB->isTerminator())
      report_fatal_error(Twine("goc-stackmap: terminator safepoint in ") +
                         F.getName());
    IRBuilder<> B(CB->getNextNode());
    auto *R = B.CreateLoad(V->getType(), Slot, Name);
    R->setVolatile(true);
    defs[CB->getParent()].push_back({R, R});
    ++reloads;
  }
  for (BasicBlock &BB : F)
    BB.renumberInstructions();
  // Def sorts first in its block (for a PHI Def, or entry when Def is null,
  // nothing in the block precedes it that matters).
  auto before = [&](Instruction *A, Instruction *B) {
    if (!A)
      return true;
    if (!B)
      return false;
    if (isa<PHINode>(A) && !isa<PHINode>(B))
      return true;
    return A->comesBefore(B);
  };
  for (auto &E : defs)
    std::sort(E.second.begin(), E.second.end(),
              [&](auto &X, auto &Y) { return X.first != Y.first && before(X.first, Y.first); });
  SSAUpdater SSA;
  SSA.Initialize(V->getType(), Name);
  for (auto &E : defs)
    SSA.AddAvailableValue(E.first, E.second.back().second);
  // Value reaching At from defs earlier in At's block, or null.
  auto local = [&](Instruction *At, bool AtEnd) -> Value * {
    auto It = defs.find(At->getParent());
    if (It == defs.end())
      return nullptr;
    Value *Found = nullptr;
    for (auto &D : It->second) {
      if (AtEnd || D.first == nullptr ||
          (D.first != At && before(D.first, At)))
        Found = D.second;
      else
        break;
    }
    return Found;
  };
  for (Use *U : Uses) {
    auto *User = cast<Instruction>(U->getUser());
    Value *NewV;
    if (auto *Phi = dyn_cast<PHINode>(User)) {
      BasicBlock *Inc = Phi->getIncomingBlock(U->getOperandNo());
      NewV = local(Inc->getTerminator(), true);
      if (!NewV)
        NewV = SSA.GetValueAtEndOfBlock(Inc);
    } else {
      NewV = local(User, false);
      if (!NewV)
        NewV = SSA.GetValueInMiddleOfBlock(User->getParent());
    }
    U->set(NewV);
  }
  return reloads;
}

} // namespace goc::sm
