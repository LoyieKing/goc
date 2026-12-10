//===- SMStackMap.cpp - the goc-stackmap pass ------------------------===//

#include "Goc/Internal/StackMap.h"

using namespace llvm;

// The backend's -O0 run (internal/pipeline): goc-reanchor does not run
// there, see anchorDirectPointerArgs.
static cl::opt<bool> GocArgSlots(
    "goc-arg-slots", cl::init(false),
    cl::desc("goc-stackmap: give pointer parameters used directly an entry "
             "slot in the frame map (-O0, where goc-reanchor does not run)"));

namespace goc::sm {

// -O0: clang stores ordinary parameters into allocas at entry,
// but uses an sret pointer directly. The fast register allocator then
// spills it, and nothing adjusts that spill after a call moves the stack:
// the result is written to the old stack (goc-reanchor gives such an
// argument a slot at -O2 and does not run at -O0). Route every other use
// of a pointer parameter through an entry slot instead; the slot is in the
// frame map for the whole function, so the copier adjusts it. Returns the
// slots.
static SmallVector<AllocaInst *, 2> anchorDirectPointerArgs(Function &F) {
  SmallVector<AllocaInst *, 2> Slots;
  bool AnySafe = false;
  for (Instruction &I : instructions(F))
    if (isSafepoint(I)) {
      AnySafe = true;
      break;
    }
  if (!AnySafe)
    return Slots;
  for (Argument &A : F.args()) {
    if (!A.getType()->isPointerTy() || A.hasByValAttr() || A.hasInAllocaAttr() ||
        A.hasPreallocatedAttr())
      continue;
    SmallVector<Use *, 8> Uses;
    for (Use &U : A.uses()) {
      auto *S = dyn_cast<StoreInst>(U.getUser());
      if (S && S->getValueOperand() == &A && S->getParent()->isEntryBlock() &&
          isa<AllocaInst>(S->getPointerOperand()->stripPointerCasts()))
        continue; // the parameter's own alloca
      // Every use, intrinsics too: an llvm.memcpy into the sret buffer
      // (return t at -O0) reads the pointer after the calls before it.
      if (isa<Instruction>(U.getUser()))
        Uses.push_back(&U);
    }
    if (Uses.empty())
      continue;
    IRBuilder<> B(&*F.getEntryBlock().getFirstInsertionPt());
    AllocaInst *Slot = B.CreateAlloca(A.getType(), nullptr, "goc.argslot");
    Slot->setAlignment(Align(8));
    B.CreateStore(&A, Slot);
    for (Use *U : Uses) {
      IRBuilder<> L(usePoint(*U));
      U->set(L.CreateLoad(A.getType(), Slot, "goc.arg"));
    }
    Slots.push_back(Slot);
  }
  return Slots;
}

// V, or a field / element address of a value in Set.
static bool derivedFrom(Value *V, const DenseSet<Value *> &Set) {
  for (unsigned D = 0; V && D < 32; ++D) {
    V = V->stripPointerCasts();
    if (Set.count(V))
      return true;
    auto *GEP = dyn_cast<GEPOperator>(V);
    if (!GEP)
      return false;
    V = GEP->getPointerOperand();
  }
  return false;
}

// The Go pointers of F (docs/design/runtime.md §3): values the color pass
// marked gptr, gptr parameters ("goc.gptr", added by the color pass), and
// what is derived from them. A pointer loaded from Go memory is one too: O3
// may rewrite a load and drop its metadata, but not its address.
static DenseSet<Value *> goPointers(Function &F) {
  DenseSet<Value *> Go;
  for (Argument &A : F.args())
    if (A.getType()->isPointerTy() &&
        F.getAttributes().hasParamAttr(A.getArgNo(), "goc.gptr"))
      Go.insert(&A);
  for (Instruction &I : instructions(F))
    if (I.getType()->isPointerTy() && !isa<AllocaInst>(I) && isGptrColored(I))
      Go.insert(&I);
  bool Changed;
  do {
    Changed = false;
    for (Instruction &I : instructions(F)) {
      if (!I.getType()->isPointerTy() || isa<AllocaInst>(I) || Go.count(&I))
        continue;
      bool In = false;
      if (auto *GEP = dyn_cast<GetElementPtrInst>(&I))
        In = derivedFrom(GEP->getPointerOperand(), Go);
      else if (isa<BitCastInst>(I) || isa<AddrSpaceCastInst>(I))
        In = Go.count(I.getOperand(0)->stripPointerCasts());
      else if (isa<PHINode>(I) || isa<SelectInst>(I)) {
        for (Value *Op : I.operands())
          if (Op->getType()->isPointerTy() && Go.count(Op->stripPointerCasts()))
            In = true;
      } else if (auto *LI = dyn_cast<LoadInst>(&I))
        In = derivedFrom(LI->getPointerOperand(), Go);
      if (In) {
        Go.insert(&I);
        Changed = true;
      }
    }
  } while (Changed);
  return Go;
}

// Byte offsets of the pointer-typed words of Ty.
static void pointerWords(Type *Ty, const DataLayout &DL, uint64_t Base,
                         SmallVectorImpl<uint64_t> &Out) {
  if (Ty->isPointerTy()) {
    Out.push_back(Base);
  } else if (auto *ST = dyn_cast<StructType>(Ty)) {
    const StructLayout *SL = DL.getStructLayout(ST);
    for (unsigned I = 0, E = ST->getNumElements(); I != E; ++I)
      pointerWords(ST->getElementType(I), DL, Base + SL->getElementOffset(I), Out);
  } else if (auto *AT = dyn_cast<ArrayType>(Ty)) {
    uint64_t Size = DL.getTypeAllocSize(AT->getElementType());
    for (uint64_t I = 0, E = std::min<uint64_t>(AT->getNumElements(), 4096); I != E; ++I)
      pointerWords(AT->getElementType(), DL, Base + I * Size, Out);
  }
}

// Whether code outside this function can write through the alloca's
// address: it reaches a call (an argument, an sret slot, inline asm), is
// stored into memory, or becomes an integer. Plain loads and stores, memory
// intrinsics and annotations of it are local accesses.
static bool addressEscapes(AllocaInst *AI) {
  SmallVector<Value *, 8> Work{AI};
  SmallPtrSet<Value *, 8> Seen{AI};
  while (!Work.empty()) {
    Value *V = Work.pop_back_val();
    for (Use &U : V->uses()) {
      auto *User = cast<Instruction>(U.getUser());
      if (isa<GetElementPtrInst, BitCastInst, AddrSpaceCastInst, PHINode, SelectInst>(User)) {
        if (Seen.insert(User).second)
          Work.push_back(User);
        continue;
      }
      if (isa<LoadInst, ICmpInst>(User))
        continue;
      if (auto *S = dyn_cast<StoreInst>(User)) {
        if (S->getValueOperand() == V)
          return true;
        continue;
      }
      if (auto *II = dyn_cast<IntrinsicInst>(User)) {
        switch (II->getIntrinsicID()) {
        case Intrinsic::ptr_annotation:
        case Intrinsic::launder_invariant_group:
        case Intrinsic::strip_invariant_group:
          if (Seen.insert(User).second)
            Work.push_back(User);
          continue;
        case Intrinsic::lifetime_start:
        case Intrinsic::lifetime_end:
        case Intrinsic::var_annotation:
        case Intrinsic::memcpy:
        case Intrinsic::memcpy_inline:
        case Intrinsic::memmove:
        case Intrinsic::memset:
        case Intrinsic::memset_inline:
        case Intrinsic::vastart:
        case Intrinsic::vacopy:
        case Intrinsic::vaend:
        case Intrinsic::dbg_declare:
        case Intrinsic::dbg_value:
        case Intrinsic::dbg_assign:
          continue;
        default:
          return true;
        }
      }
      return true;
    }
  }
  return false;
}

// The value a store writes is a pointer this function cannot classify: not
// a constant and not a global, so it may be a stack address that came from
// a call, a parameter or memory.
static bool opaquePointerValue(Value *V) {
  if (isa<Constant>(V))
    return false;
  Type *T = V->getType();
  return T->isPointerTy() || T->isAggregateType() || T->isVectorTy() ||
         T->isIntegerTy(64) || T->isIntegerTy(128);
}

// Pointers this function reads back from places a callee may have filled
// with a stack address: a pointer field of a frame object whose address
// escaped (fill(&t, &x); ... t.p), and a pointer member of a struct result
// returned in registers. Like any stack-derived value they need a root while
// live across a safepoint; the frame words themselves are handled in
// goc-stackmap. Only loads of a pointer-typed field qualify: a union read as
// a pointer may hold an integer, which the copier rejects.
//
// A pointer loaded through a stack address (StackMemory: *pp where the
// caller passed &p, a field of the caller's struct) is one too: stack
// memory may hold raw stack addresses, only C and Go memory may not.
static DenseSet<Value *>
outFieldPointers(Function &F, const DataLayout &DL,
                 function_ref<bool(Value *)> StackMemory) {
  DenseSet<Value *> Out;
  DenseMap<AllocaInst *, bool> Escapes;
  for (Instruction &I : instructions(F)) {
    if (!I.getType()->isPointerTy())
      continue;
    if (auto *LI = dyn_cast<LoadInst>(&I)) {
      Value *Addr = LI->getPointerOperand();
      while (auto *Ann = dyn_cast<IntrinsicInst>(Addr)) {
        if (Ann->getIntrinsicID() != Intrinsic::ptr_annotation)
          break;
        Addr = Ann->getArgOperand(0);
      }
      int64_t Off = 0;
      auto *AI = dyn_cast_or_null<AllocaInst>(GetPointerBaseWithConstantOffset(Addr, Off, DL));
      if (!AI && StackMemory(Addr)) {
        Out.insert(&I);
        continue;
      }
      if (!AI || !AI->isStaticAlloca() || AI->isArrayAllocation() || Off < 0 ||
          AI->getMetadata("goc.root"))
        continue;
      auto It = Escapes.find(AI);
      if (It == Escapes.end())
        It = Escapes.insert({AI, addressEscapes(AI)}).first;
      if (!It->second)
        continue;
      SmallVector<uint64_t, 8> Words;
      pointerWords(AI->getAllocatedType(), DL, 0, Words);
      if (is_contained(Words, uint64_t(Off)))
        Out.insert(&I);
    } else if (auto *EV = dyn_cast<ExtractValueInst>(&I)) {
      Value *Agg = EV->getAggregateOperand();
      while (auto *Inner = dyn_cast<ExtractValueInst>(Agg))
        Agg = Inner->getAggregateOperand();
      auto *CB = dyn_cast<CallBase>(Agg);
      if (CB && !CB->isInlineAsm() && !isa<IntrinsicInst>(CB))
        Out.insert(&I);
    }
  }
  bool Changed;
  do {
    Changed = false;
    for (Instruction &I : instructions(F)) {
      if (!I.getType()->isPointerTy() || isa<AllocaInst, LoadInst>(I) || Out.count(&I))
        continue;
      bool In = false;
      if (auto *GEP = dyn_cast<GetElementPtrInst>(&I))
        In = derivedFrom(GEP->getPointerOperand(), Out);
      else if (isa<BitCastInst>(I) || isa<AddrSpaceCastInst>(I))
        In = Out.count(I.getOperand(0)->stripPointerCasts());
      else if (isa<PHINode>(I) || isa<SelectInst>(I))
        for (Value *Op : I.operands())
          In |= Op->getType()->isPointerTy() && Out.count(Op->stripPointerCasts());
      if (In) {
        Out.insert(&I);
        Changed = true;
      }
    }
  } while (Changed);
  return Out;
}

struct GocStackMap : PassInfoMixin<GocStackMap> {
  PreservedAnalyses run(Function &F, FunctionAnalysisManager &FAM) {
    if (F.isDeclaration())
      return PreservedAnalyses::all();
    bool Hoisted = hoistTlsG(F);
    SmallVector<AllocaInst *, 2> argSlots;
    if (GocArgSlots)
      argSlots = anchorDirectPointerArgs(F);
    Hoisted |= !argSlots.empty();

    const DataLayout &DL = F.getParent()->getDataLayout();
    // Computed before this pass rewrites uses. Includes allocas, GEPs of
    // them, and loads of slots that actually hold those addresses.
    DenseSet<Value *> stackDerived = stackAddresses(F, DL);
    DenseSet<Value *> goPtrs = goPointers(F);
    bool anySafepoint = false;
    for (Instruction &I : instructions(F))
      if (isSafepoint(I)) {
        anySafepoint = true;
        break;
      }
    // A gptr parameter stays a root for the whole call, so the Go caller
    // need not keep the object alive (runtime.KeepAlive) while C runs. At
    // -O0 its own gptr-colored entry slot already is that root.
    SmallVector<AllocaInst *, 2> goArgSlots;
    for (Argument &A : F.args()) {
      if (!anySafepoint || !goPtrs.count(&A))
        continue;
      bool Needed = false;
      for (User *U : A.users()) {
        auto *St = dyn_cast<StoreInst>(U);
        auto *Own = St && St->getValueOperand() == &A
                        ? dyn_cast<AllocaInst>(St->getPointerOperand()->stripPointerCasts())
                        : nullptr;
        if (!(Own && isGptrColored(*Own)))
          Needed = true;
      }
      if (!Needed)
        continue;
      IRBuilder<> B(&*F.getEntryBlock().getFirstInsertionPt());
      AllocaInst *Slot = B.CreateAlloca(A.getType(), nullptr, "goc.gptr.arg");
      Slot->setAlignment(Align(8));
      B.CreateStore(&A, Slot)->setVolatile(true);
      goArgSlots.push_back(Slot);
    }
    Hoisted |= !goArgSlots.empty();
    DenseSet<const Argument *> stackFormals;
    for (User *U : F.users()) {
      auto *CB = dyn_cast<CallBase>(U);
      if (!CB || CB->getCalledFunction() != &F)
        continue;
      for (unsigned i = 0; i < CB->arg_size() && i < F.arg_size(); ++i) {
        Value *Actual = CB->getArgOperand(i);
        if (!Actual->getType()->isPointerTy())
          continue;
        int64_t Offset = 0;
        if (isa_and_nonnull<AllocaInst>(GetPointerBaseWithConstantOffset(
                Actual, Offset, DL)))
          stackFormals.insert(F.getArg(i));
      }
    }
    DenseSet<AllocaInst *> stackFormalSlots(argSlots.begin(), argSlots.end());
    if (!stackFormals.empty())
      for (Instruction &I : F.getEntryBlock()) {
        auto *S = dyn_cast<StoreInst>(&I);
        if (!S || !stackFormals.count(dyn_cast<Argument>(S->getValueOperand())))
          continue;
        auto *Slot = dyn_cast<AllocaInst>(S->getPointerOperand()->stripPointerCasts());
        if (Slot && Slot->getAllocatedType()->isPointerTy())
          stackFormalSlots.insert(Slot);
      }
    auto stackMemory = [&](Value *Addr) {
      Value *Base = getUnderlyingObject(Addr);
      if (stackDerived.count(Addr) || stackDerived.count(Base))
        return true;
      if (auto *A = dyn_cast<Argument>(Base))
        return stackFormals.count(A) != 0;
      if (auto *LI = dyn_cast<LoadInst>(Base))
        return stackFormalSlots.count(dyn_cast<AllocaInst>(
                   LI->getPointerOperand()->stripPointerCasts())) != 0;
      return false;
    };
    DenseSet<Value *> outPtrs = outFieldPointers(F, DL, stackMemory);

    // Only *pointer-typed* values: the color pass also marks integer-typed
    // values (a uintptr_t may hold a stack pointer after goc_uptr_as_sptr), but
    // a slot holding such an integer must not be reported as a pointer — the
    // runtime rejects that loudly ("bad pointer in frame").
    SmallVector<Instruction *, 16> sptr;
    for (Instruction &I : instructions(F)) {
      // An alloca is a frame index, not a pointer word retained across a
      // safepoint. LLVM rematerializes its address from the adjusted BP;
      // rewriting its memory uses through a root would obscure the slot's
      // identity from the real-MF map extractor.
      if (!I.getType()->isPointerTy() || isa<AllocaInst>(I))
        continue;
      auto *LI = dyn_cast<LoadInst>(&I);
      bool FromStackFormal = LI && stackFormalSlots.count(
          dyn_cast<AllocaInst>(LI->getPointerOperand()->stripPointerCasts()));
      // A gptr is a root the same way: spilled across each safepoint it is
      // live over. The runtime never adjusts it (Go's heap does not move).
      if (isSptrColored(I) || FromStackFormal || stackDerived.count(&I) ||
          goPtrs.count(&I) || outPtrs.count(&I))
        sptr.push_back(&I);
    }
    bool Changed = Hoisted;
    if (!sptr.empty()) {
      Changed = true;
      // The frame map marks an sptr-holding alloca for the whole function, so
      // a slot that has not been assigned yet would hold junk — and the
      // runtime validates every marked slot ("bad pointer in frame" for
      // 0 < p < 4096). Zero-initialising pointer allocas is free of false
      // positives: 0 is skipped by adjustpointers, and a later store makes the
      // slot a real pointer. (Reading an uninitialised variable is UB in C.)
      SmallVector<AllocaInst *, 8> inits;
      for (Instruction &I : instructions(F))
        if (auto *Slot = dyn_cast<AllocaInst>(&I))
          if (Slot->getAllocatedType()->isPointerTy() && !Slot->isArrayAllocation() &&
              !stackFormalSlots.count(Slot) && !isSptrColored(*Slot) &&
              !isGptrColored(*Slot) && !is_contained(goArgSlots, Slot))
            inits.push_back(Slot);
      for (AllocaInst *Slot : inits) {
        IRBuilder<> B(Slot->getNextNode());
        B.CreateStore(ConstantPointerNull::get(cast<PointerType>(Slot->getAllocatedType())), Slot);
      }
    }

    // A pointer can also be stored in one word of a stack aggregate (for
    // example JSValue.u or va_list.overflow_arg_area). The address of that
    // word is often rooted above and reloaded through goc.spill.root, so the
    // textual IR after this pass no longer identifies its frame object. Tag
    // the *writer* (a store, or va_start/va_copy, whose backend lowering fills
    // va_list.overflow_arg_area/reg_save_area with stack addresses) with its
    // original alloca and byte offsets before rewriting uses; the post-PEI map
    // extractor resolves that alloca to an actual BP offset. Initialize the
    // words first: they are marked for the entire frame, including calls
    // preceding this particular writer.
    DenseMap<AllocaInst *, SmallVector<uint64_t, 4>> frameWords;
    auto tagWords = [&](Instruction &Writer, AllocaInst *Slot,
                        ArrayRef<uint64_t> Words) {
      TypeSize Size = DL.getTypeAllocSize(Slot->getAllocatedType());
      for (uint64_t off : Words)
        if (Size.isScalable() || off + 8 > Size.getFixedValue())
          report_fatal_error("goc-stackmap: pointer word outside its frame alloca");
      auto &previous = frameWords[Slot];
      for (uint64_t off : Words)
        if (std::find(previous.begin(), previous.end(), off) == previous.end())
          previous.push_back(off);
      Writer.setMetadata("goc.frame.words", goc::frameWordsTag(Slot, Words));
    };
    for (Instruction &I : instructions(F))
      if (auto *Slot = dyn_cast<AllocaInst>(&I))
        if (Slot->getAllocatedType()->isPointerTy() &&
            !Slot->isArrayAllocation() &&
            (isSptrColored(*Slot) || isGptrColored(*Slot) ||
             is_contained(goArgSlots, Slot))) {
          tagWords(*Slot, Slot, {0});
        }
    // A struct copied out of Go memory into a local: its pointer fields now
    // hold Go pointers (struct N n = *gp at -O0).
    for (Instruction &I : instructions(F)) {
      auto *Copy = dyn_cast<MemTransferInst>(&I);
      if (!Copy || !derivedFrom(Copy->getSource(), goPtrs))
        continue;
      int64_t DstOffset = 0;
      auto *Dst = dyn_cast_or_null<AllocaInst>(
          GetPointerBaseWithConstantOffset(Copy->getDest(), DstOffset, DL));
      auto *Len = dyn_cast<ConstantInt>(Copy->getLength());
      if (!Dst || !Len || Dst->isArrayAllocation() || DstOffset < 0)
        continue;
      SmallVector<uint64_t, 8> All, Words;
      pointerWords(Dst->getAllocatedType(), DL, 0, All);
      for (uint64_t Off : All)
        if (Off % 8 == 0 && Off >= uint64_t(DstOffset) &&
            Off + 8 <= uint64_t(DstOffset) + Len->getZExtValue())
          Words.push_back(Off);
      if (!Words.empty())
        tagWords(*Copy, Dst, Words);
    }
    for (Instruction &I : instructions(F)) {
      if (auto *VA = dyn_cast<IntrinsicInst>(&I)) {
        if (VA->getIntrinsicID() != Intrinsic::vastart &&
            VA->getIntrinsicID() != Intrinsic::vacopy)
          continue;
        // x86-64 va_list element: { i32 gp, i32 fp, ptr overflow, ptr save }.
        int64_t Offset = 0;
        auto *Slot = dyn_cast_or_null<AllocaInst>(GetPointerBaseWithConstantOffset(
            VA->getArgOperand(0), Offset, DL));
        if (!Slot || Slot->isArrayAllocation() || Offset < 0 || Offset % 8)
          report_fatal_error("goc-stackmap: va_list is not a fixed frame object");
        uint64_t Base = uint64_t(Offset);
        tagWords(*VA, Slot, {Base + 8, Base + 16});
        continue;
      }
      auto *S = dyn_cast<StoreInst>(&I);
      if (!S || !S->getValueOperand()->getType()->isPointerTy())
        continue;
      if (auto *A = dyn_cast<Argument>(S->getValueOperand())) {
        auto *Own = dyn_cast<AllocaInst>(S->getPointerOperand());
        if (Own && llvm::is_contained(argSlots, Own)) {
          tagWords(*S, Own, {0});
          continue;
        }
        if (stackFormals.count(A)) {
          auto *Slot = dyn_cast<AllocaInst>(S->getPointerOperand()->stripPointerCasts());
          if (Slot && stackFormalSlots.count(Slot)) {
            tagWords(*S, Slot, {0});
            continue;
          }
        }
      }
      auto *V = dyn_cast<Instruction>(S->getValueOperand());
      int64_t StoredOff = 0;
      Value *StoredBase = GetPointerBaseWithConstantOffset(
          S->getValueOperand(), StoredOff, DL);
      // A GEP of a stack argument (&s->token) may not itself be in the set if
      // instcombine folded the base. The field address is still a stack pointer
      // and the slot that keeps it across calls must be in the frame map.
      if (!(V && isSptrColored(*V)) && !stackDerived.count(S->getValueOperand()) &&
          !(StoredBase && stackDerived.count(StoredBase)) &&
          !derivedFrom(S->getValueOperand(), goPtrs) &&
          !derivedFrom(S->getValueOperand(), outPtrs))
        continue;

      // A store into an annotated field (h.p = ... for gptr(T) p) goes
      // through llvm.ptr.annotation, which the base walk does not look into.
      Value *Address = S->getPointerOperand();
      while (auto *Ann = dyn_cast<IntrinsicInst>(Address)) {
        if (Ann->getIntrinsicID() != Intrinsic::ptr_annotation)
          break;
        Address = Ann->getArgOperand(0);
      }
      int64_t Offset = 0;
      auto *Slot = frameAlloca(Address, Offset, DL);
      SmallVector<uint64_t, 4> words;
      if (Slot) {
        if (Offset >= 0 && Offset % 8 == 0)
          words.push_back(uint64_t(Offset));
      } else {
        // A runtime index into a small local pointer array can name any of
        // its words; report all of them rather than guessing the index.
        Slot = dyn_cast<AllocaInst>(getUnderlyingObject(Address));
        auto *Array = Slot ? dyn_cast<ArrayType>(Slot->getAllocatedType()) : nullptr;
        if (Array && Array->getElementType()->isPointerTy() &&
            Array->getNumElements() <= 64)
          for (uint64_t j = 0; j < Array->getNumElements(); ++j)
            words.push_back(j * 8);
      }
      if (!Slot || words.empty() || Slot->isArrayAllocation())
        continue; // unresolved stack addresses fail closed in the extractor
      tagWords(*S, Slot, words);
    }
    // A stack pointer can reach a frame aggregate without a store this
    // function can see: a callee fills it through its address (fill(&t, &x),
    // an sret result, rs[i].p = &xs[i] in a helper, a struct reached through
    // another one), or this function stores into it a value it cannot
    // classify (a call result, a parameter, a load). Every pointer word of
    // such an aggregate is in the map for the whole function. That is safe
    // for words that hold something else: adjustpointers moves only values
    // inside the old stack, the collector ignores pointers outside the Go
    // heap, and the words start zeroed. These "soft" words never make a copy
    // fail closed below (a copy of them to C memory is not an error: the
    // word may well be a C pointer).
    DenseSet<std::pair<AllocaInst *, uint64_t>> softWords;
    auto softTag = [&](Instruction &Writer, AllocaInst *Slot, uint64_t Start,
                       uint64_t Bytes) {
      SmallVector<uint64_t, 8> All, Words;
      pointerWords(Slot->getAllocatedType(), DL, 0, All);
      auto &Strict = frameWords[Slot];
      for (uint64_t Off : All)
        if (Off % 8 == 0 && Off >= Start && Off + 8 <= Start + Bytes) {
          Words.push_back(Off);
          if (!is_contained(Strict, Off))
            softWords.insert({Slot, Off});
        }
      if (Words.empty()) {
        if (Strict.empty())
          frameWords.erase(Slot);
        return;
      }
      tagWords(Writer, Slot, Words);
    };
    auto frameObject = [&](Value *Addr, int64_t &Off) -> AllocaInst * {
      while (auto *Ann = dyn_cast<IntrinsicInst>(Addr)) {
        if (Ann->getIntrinsicID() != Intrinsic::ptr_annotation)
          break;
        Addr = Ann->getArgOperand(0);
      }
      auto *AI = dyn_cast_or_null<AllocaInst>(
          GetPointerBaseWithConstantOffset(Addr, Off, DL));
      if (!AI || !AI->isStaticAlloca() || AI->isArrayAllocation() || Off < 0)
        return nullptr;
      return AI;
    };
    for (Instruction &I : instructions(F)) {
      auto *AI = dyn_cast<AllocaInst>(&I);
      if (!AI || !AI->isStaticAlloca() || AI->isArrayAllocation() ||
          AI->getMetadata("goc.root") || !addressEscapes(AI))
        continue;
      TypeSize Size = DL.getTypeAllocSize(AI->getAllocatedType());
      if (!Size.isScalable())
        softTag(*AI, AI, 0, Size.getFixedValue());
    }
    for (Instruction &I : instructions(F)) {
      int64_t Off = 0;
      AllocaInst *Slot = nullptr;
      uint64_t Bytes = 0;
      if (auto *S = dyn_cast<StoreInst>(&I)) {
        if (!opaquePointerValue(S->getValueOperand()))
          continue;
        Slot = frameObject(S->getPointerOperand(), Off);
        // Pointer-typed locals have their own rules above (stack formals,
        // stack-derived loads); this one is for fields of aggregates.
        if (Slot && !Slot->getAllocatedType()->isAggregateType())
          continue;
        Bytes = DL.getTypeStoreSize(S->getValueOperand()->getType()).getFixedValue();
      } else if (auto *Copy = dyn_cast<MemTransferInst>(&I)) {
        int64_t SrcOff = 0;
        // Frame-to-frame copies carry their words in the loop below.
        if (frameObject(Copy->getSource(), SrcOff))
          continue;
        auto *Len = dyn_cast<ConstantInt>(Copy->getLength());
        Slot = frameObject(Copy->getDest(), Off);
        if (Slot && !Slot->getAllocatedType()->isAggregateType())
          continue;
        if (Slot && !Len) {
          TypeSize Size = DL.getTypeAllocSize(Slot->getAllocatedType());
          Bytes = Size.isScalable() ? 0 : Size.getFixedValue() - uint64_t(Off);
        } else if (Len) {
          Bytes = Len->getZExtValue();
        }
      }
      if (Slot && Bytes && !Slot->getMetadata("goc.root"))
        softTag(I, Slot, uint64_t(Off), Bytes);
    }
    auto isSoft = [&](AllocaInst *Slot, uint64_t Off) {
      return softWords.count({Slot, Off}) != 0;
    };

    // Clang lowers `link = (Struct){old_stack_ptr, ...}` as stores into a
    // compound-literal alloca followed by memcpy to `link`. Mapping only the
    // source leaves the live destination pointer stale after copystack. Track
    // exact alloca-to-alloca copies (including transitive copies) before
    // finalizing the frame bitmap; do not mistake a copied pointer field for
    // an encoded heap field or blanket-mark the whole aggregate.
    SmallVector<MemTransferInst *, 16> copies;
    for (Instruction &I : instructions(F))
      if (auto *Copy = dyn_cast<MemTransferInst>(&I))
        copies.push_back(Copy);
    bool Again;
    do {
      Again = false;
      for (MemTransferInst *Copy : copies) {
        int64_t SrcOffset = 0, DstOffset = 0;
        auto *Src = dyn_cast_or_null<AllocaInst>(GetPointerBaseWithConstantOffset(
            Copy->getSource(), SrcOffset, DL));
        if (!Src || !frameWords.count(Src))
          continue;
        auto *Size = dyn_cast<ConstantInt>(Copy->getLength());
        bool AllSoft = all_of(frameWords[Src], [&](uint64_t Off) { return isSoft(Src, Off); });
        if (!Size || SrcOffset < 0) {
          if (AllSoft)
            continue;
          report_fatal_error("goc-stackmap: dynamic copy of a pointer-bearing frame object");
        }
        // O3 turns a field copy into llvm.memcpy of a subrange. The alloca
        // may hold a stack address in a word this copy does not touch (a
        // ValueBuffer's inline storage pointer sits beside the bytes being
        // moved to the heap). Only a copied pointer word has to be tracked.
        uint64_t Start = uint64_t(SrcOffset);
        uint64_t Bytes = Size->getZExtValue();
        SmallVector<uint64_t, 4> Overlap;
        bool OverlapSoft = true;
        for (uint64_t Off : frameWords[Src]) {
          if (Off < Start || Off - Start >= Bytes)
            continue;
          if (Off - Start + 8 > Bytes) {
            if (isSoft(Src, Off))
              continue;
            report_fatal_error("goc-stackmap: partial copy of a pointer word");
          }
          Overlap.push_back(Off);
          OverlapSoft &= isSoft(Src, Off);
        }
        if (Overlap.empty())
          continue;
        auto *Dst = dyn_cast_or_null<AllocaInst>(GetPointerBaseWithConstantOffset(
            Copy->getDest(), DstOffset, DL));
        if (!Dst || Dst->isArrayAllocation() || DstOffset < 0) {
          if (OverlapSoft)
            continue;
          report_fatal_error("goc-stackmap: pointer-bearing frame copy has an untracked destination");
        }
        SmallVector<uint64_t, 4> New;
        SmallVector<uint64_t, 4> Mapped;
        SmallVector<uint64_t, 8> DstPointers;
        pointerWords(Dst->getAllocatedType(), DL, 0, DstPointers);
        for (uint64_t Off : Overlap) {
          uint64_t Target = uint64_t(DstOffset) + Off - Start;
          bool Soft = isSoft(Src, Off);
          // A soft word may be copied into a byte buffer or a scalar field,
          // which then holds arbitrary bits: follow it only into a pointer
          // field of the destination.
          if (Soft && !is_contained(DstPointers, Target))
            continue;
          Mapped.push_back(Target);
          auto &Existing = frameWords[Dst];
          if (std::find(Existing.begin(), Existing.end(), Target) == Existing.end()) {
            New.push_back(Target);
            if (Soft)
              softWords.insert({Dst, Target});
          } else if (!Soft) {
            softWords.erase({Dst, Target});
          }
        }
        if (Mapped.empty())
          continue;
        if (!New.empty()) {
          tagWords(*Copy, Dst, Mapped);
          Again = true;
        }
      }
    } while (Again);
    for (auto &entry : frameWords) {
      Changed = true;
      // An optimizer can replace or fold the writer that first identified a
      // pointer word. The alloca is kept alive by the volatile initialization
      // below; attach the complete map to it as well so frame extraction
      // remains valid after IR optimization.
      tagWords(*entry.first, entry.first, entry.second);
      IRBuilder<> B(entry.first->getNextNode());
      for (uint64_t off : entry.second) {
        auto *Init = B.CreateStore(B.getInt64(0), B.CreateGEP(B.getInt8Ty(),
                                                                entry.first, B.getInt64(off)));
        // This word is in the Go frame bitmap for the whole function. Keep
        // its physical slot even if LLVM scalarizes every ordinary use.
        Init->setVolatile(true);
      }
    }
    auto &DT = FAM.getResult<DominatorTreeAnalysis>(F);
    Module *M = F.getParent();
    FunctionCallee SM =
        Intrinsic::getDeclaration(M, Intrinsic::experimental_stackmap);

    uint64_t id = 0;
    SmallVector<CallBase *, 16> sites;
    for (Instruction &I : instructions(F)) {
      auto *CB = dyn_cast<CallBase>(&I);
      if (!CB || CB->isInlineAsm() || isNonSafepointIntrinsic(*CB) ||
          CB->isDebugOrPseudoInst())
        continue;
      sites.push_back(CB);
    }

    DenseMap<CallBase *, SmallVector<Instruction *, 16>> liveAt;
    DenseMap<Instruction *, std::unique_ptr<CrossCallLiveness>> liveness;
    for (Instruction *V : sptr) {
      SmallVector<Instruction *, 16> pts;
      for (Use &U : V->uses())
        if (isa<Instruction>(U.getUser()))
          pts.push_back(usePoint(U));
      liveness[V] = std::make_unique<CrossCallLiveness>(V, pts);
    }
    for (CallBase *CB : sites) {
      for (Instruction *V : sptr) {
        if (V == CB || !DT.dominates(V, CB))
          continue;
        if (liveness[V]->liveAcross(CB)) {
          liveAt[CB].push_back(V);
          continue;
        }
        // An argument is live through the call even when its last use is
        // precisely that call. A callee can grow the stack before it reads
        // the argument, so dropping last-use sptr values loses a root.
        bool liveHere = false;
        for (Value *Arg : CB->args())
          if (Arg == V) {
            liveHere = true;
            break;
          }
        // PHI operands are used on their incoming edges, not in the PHI block.
        // A call on an incoming edge can therefore keep an SSA value alive
        // even though it does not dominate the PHI instruction.
        for (User *U : V->users()) {
          auto *UI = dyn_cast<Instruction>(U);
          if (!UI)
            continue;
          if (auto *Phi = dyn_cast<PHINode>(UI)) {
            for (unsigned n = 0; n < Phi->getNumIncomingValues(); ++n)
              if (Phi->getIncomingValue(n) == V &&
                  DT.dominates(CB, Phi->getIncomingBlock(n)->getTerminator())) {
                liveHere = true;
                break;
              }
          } else if (DT.dominates(CB, UI)) {
            liveHere = true;
          }
          if (liveHere)
            break;
        }
        if (liveHere)
          liveAt[CB].push_back(V);
      }
    }

    DenseMap<Instruction *, AllocaInst *> roots;
    for (Instruction *V : sptr) {
      bool needRoot = false;
      // A static alloca address is rbp+off. Rematerialize it at the use
      // instead of storing it in the prologue; morestack adjusts rbp.
      if (rematerializableFrameAddress(V, DL))
        continue; // rematCrossSafepointUses runs after this loop
      for (CallBase *CB : sites)
        if (auto It = liveAt.find(CB); It != liveAt.end())
          for (Instruction *Live : It->second)
            needRoot |= Live == V;
      if (!needRoot)
        continue;

      IRBuilder<> Entry(&*F.getEntryBlock().getFirstInsertionPt());
      auto *Root = Entry.CreateAlloca(V->getType(), nullptr, "goc.spill.root");
      goc::markRoot(Root, "spill");
      roots[V] = Root;

      // Remember original users before adding the save. The slot is the
      // stackmap root. Between safepoints the reloaded SSA value stays in a
      // register; the next safepoint reloads, because morestack may have
      // adjusted the slot. The store and the reload stay volatile so DSE
      // cannot drop the store (the stackmap names the slot address) and so
      // the post-call load is not forwarded from before the call.
      SmallVector<Use *, 16> uses;
      for (Use &U : V->uses())
        uses.push_back(&U);
      Instruction *IP = isa<PHINode>(V) ? V->getParent()->getFirstNonPHI()
                                        : V->getNextNode();
      if (!IP)
        IP = V->getParent()->getTerminator();
      IRBuilder<> Save(IP);
      Save.CreateStore(V, Root)->setVolatile(true);
      // The next safepoint V is live across reloads: morestack may have
      // adjusted the slot, and a callee-saved copy of the pre-call bits is
      // not adjusted. Volatile stops the post-call load from being
      // forwarded. Uses on safepoint-free paths keep the SSA value (PHIs
      // join it with the reloads). Frame addresses are not spilled here;
      // GocFrameAddrFix re-derives them after tail duplication.
      SmallVector<Use *, 16> rewrite;
      for (Use *U : uses) {
        auto *UserInst = dyn_cast<Instruction>(U->getUser());
        if (!UserInst)
          report_fatal_error("goc-stackmap: non-instruction sptr user");
        if (auto *Call = dyn_cast<CallBase>(UserInst))
          if (isNonSafepointIntrinsic(*Call))
            continue; // preserve the original alloca for annotations
        rewrite.push_back(U);
      }
      rewriteWithSafepointReloads(F, V, V, Root, rewrite, "goc.spill.reload");
    }
    for (Instruction *V : sptr)
      if (rematerializableFrameAddress(V, DL))
        Changed |= rematCrossSafepointUses(V, DL, F) != 0;
    for (Argument &A : F.args())
      if (A.hasByValAttr())
        Changed |= rematCrossSafepointUses(&A, DL, F) != 0;

    // Stack-passed pointer arguments are reported as Constant locations: the
    // byte offset from SP at the call (the extractor converts it to a BP
    // distance with the fixed frame size). They are exact per call, so once a
    // function has any, *every* call gets its own record: a call without one
    // would inherit the previous call's map and mark whatever scalar now sits
    // in that outgoing word.
    DenseMap<CallBase *, SmallVector<int64_t, 4>> outgoing;
    bool anyOutgoing = false;
    for (CallBase *CB : sites) {
      if (CB->isInlineAsm())
        continue;
      SmallVector<int64_t, 4> offsets;
      // An intrinsic is lowered inline or to a libcall of scalars; it never
      // passes a pointer in its own outgoing stack area (vector.reduce.add on
      // a <8 x i64> would otherwise count as an unmodelled SysV argument).
      const Function *Callee = CB->getCalledFunction();
      bool Intrinsic = Callee && Callee->isIntrinsic();
      if (!outgoingPointerWords(*CB, DL, offsets) && !Intrinsic)
        report_fatal_error(Twine("goc-stackmap: unmodelled SysV argument in a call from ") +
                           F.getName());
      if (Intrinsic)
        offsets.clear();
      anyOutgoing |= !offsets.empty();
      outgoing[CB] = std::move(offsets);
    }

    for (CallBase *CB : sites) {
      auto It = liveAt.find(CB);
      bool hasRoots = It != liveAt.end() && !It->second.empty();
      if (!hasRoots && !anyOutgoing)
        continue;
      Changed = true;
      IRBuilder<> B(CB);
      SmallVector<Value *, 18> args;
      args.push_back(ConstantInt::get(B.getInt64Ty(), GocStackMapTag | ++id));
      args.push_back(ConstantInt::get(B.getInt32Ty(), 0)); // no shadow bytes
      if (hasRoots)
        for (Instruction *V : It->second)
          if (AllocaInst *Root = roots.lookup(V))
            args.push_back(Root);
      for (int64_t off : outgoing.lookup(CB))
        args.push_back(ConstantInt::get(B.getInt64Ty(), off));
      B.CreateCall(SM, args);
    }

    // Do not add noinline. Inlining already ran; an inlined body is this
    // function's frame, and goc-llc emits the stack check only for functions
    // that still exist. Stamping noinline here would only block a later
    // pass, and a later inline would invalidate the maps just recorded.
    return Changed ? PreservedAnalyses::none() : PreservedAnalyses::all();
  }

  static bool isRequired() { return true; }
};

void addGocStackMap(FunctionPassManager &FPM) { FPM.addPass(GocStackMap()); }

} // namespace goc::sm
