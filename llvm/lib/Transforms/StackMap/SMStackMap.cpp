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

// The slots of the values that get a root (goc.spill.root). Values whose
// lives do not overlap share one, as StackColoring would share them if
// they had lifetime markers: a slot is in the map only at a safepoint one
// of its values is live across, and it holds that value from its
// definition on. In SSA form two values interfere iff one is live where
// the other is defined (the save follows the definition, or the PHIs of
// its block). V8's parser keeps its state on the stack, and every pointer
// read through `this` that lives across a call has a root: one slot each
// made its frames 18 % larger.
static DenseMap<Instruction *, AllocaInst *>
shareRootSlots(Function &F, ArrayRef<Instruction *> Values,
               DenseMap<Instruction *, std::unique_ptr<CrossCallLiveness>> &Liveness) {
  auto LiveAt = [&](Instruction *V, Instruction *D) {
    if (isa<PHINode>(V) && isa<PHINode>(D) && V->getParent() == D->getParent())
      return true; // both saved after the PHIs
    return Liveness[V]->liveAcross(D);
  };
  struct Slot {
    AllocaInst *A;
    SmallVector<Instruction *, 4> Values;
  };
  SmallVector<Slot, 8> Slots;
  DenseMap<Instruction *, AllocaInst *> Out;
  IRBuilder<> Entry(&*F.getEntryBlock().getFirstInsertionPt());
  for (Instruction *V : Values) {
    Slot *Free = nullptr;
    for (Slot &S : Slots) {
      if (S.A->getAllocatedType() != V->getType())
        continue;
      if (none_of(S.Values, [&](Instruction *W) { return LiveAt(W, V) || LiveAt(V, W); })) {
        Free = &S;
        break;
      }
    }
    if (!Free) {
      auto *A = Entry.CreateAlloca(V->getType(), nullptr, "goc.spill.root");
      goc::markRoot(A, "spill");
      Slots.push_back({A, {}});
      Free = &Slots.back();
    }
    Free->Values.push_back(V);
    Out[V] = Free->A;
  }
  return Out;
}

// -O0: clang stores ordinary parameters into allocas at entry,
// but uses an sret pointer directly, and stores the parameters after the call
// that allocates a shadow frame. The fast register allocator then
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
  // Allocating the shadow frame is a safepoint, and clang's stores of the
  // parameters come after it.
  SmallPtrSet<StoreInst *, 8> Early;
  for (Instruction &I : F.getEntryBlock()) {
    if (isSafepoint(I))
      break;
    if (auto *S = dyn_cast<StoreInst>(&I))
      Early.insert(S);
  }
  for (Argument &A : F.args()) {
    if (!A.getType()->isPointerTy() || A.hasByValAttr() || A.hasInAllocaAttr() ||
        A.hasPreallocatedAttr())
      continue;
    SmallVector<Use *, 8> Uses;
    for (Use &U : A.uses()) {
      auto *S = dyn_cast<StoreInst>(U.getUser());
      if (S && S->getValueOperand() == &A && Early.count(S) &&
          isa<AllocaInst>(S->getPointerOperand()->stripPointerCasts()))
        continue; // the parameter's own alloca, before any call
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

// A small fixed-size memcpy / memset must not become a call to the C
// library: a goc object has none, and whether llc expands one in place
// depends on its instruction selector (AArch64 FastISel at -O0 calls memcpy
// for 40 bytes). The .inline forms are always expanded.
bool inlineSmallMemOps(Function &F) {
  constexpr uint64_t Max = 256;
  SmallVector<MemIntrinsic *, 8> Ops;
  for (Instruction &I : instructions(F))
    if (auto *MI = dyn_cast<MemIntrinsic>(&I)) {
      auto *Len = dyn_cast<ConstantInt>(MI->getLength());
      Intrinsic::ID ID = MI->getIntrinsicID();
      if (Len && Len->getZExtValue() <= Max && !MI->isVolatile() &&
          (ID == Intrinsic::memcpy || ID == Intrinsic::memset))
        Ops.push_back(MI);
    }
  for (MemIntrinsic *MI : Ops) {
    IRBuilder<> B(MI);
    CallInst *New;
    if (auto *MC = dyn_cast<MemCpyInst>(MI))
      New = B.CreateMemCpyInline(MC->getRawDest(), MC->getDestAlign(),
                                 MC->getRawSource(), MC->getSourceAlign(),
                                 MC->getLength());
    else
      New = B.CreateMemSetInline(MI->getRawDest(), MI->getDestAlign(),
                                 cast<MemSetInst>(MI)->getValue(), MI->getLength());
    New->copyMetadata(*MI);
    New->setAttributes(MI->getAttributes());
    MI->replaceAllUsesWith(New);
    MI->eraseFromParent();
  }
  return !Ops.empty();
}

struct GocStackMap : PassInfoMixin<GocStackMap> {
  PreservedAnalyses run(Function &F, FunctionAnalysisManager &FAM) {
    if (F.isDeclaration())
      return PreservedAnalyses::all();
    bool Hoisted = explicitLibcalls(F, /*Optimize=*/!GocArgSlots);
    Hoisted |= inlineSmallMemOps(F);
    Hoisted |= localizeTlsG(F);
    Hoisted |= sinkPointerIntegers(F);
    SmallVector<Value *, 4> vectorElts;
    Hoisted |= splitPointerVectors(F, vectorElts);
    SmallVector<AllocaInst *, 2> argSlots;
    if (GocArgSlots)
      argSlots = anchorDirectPointerArgs(F);
    Hoisted |= !argSlots.empty();

    const DataLayout &DL = F.getParent()->getDataLayout();
    // Computed before this pass rewrites uses. Includes allocas, GEPs of
    // them, and loads of slots that actually hold those addresses.
    DenseSet<Value *> stackDerived = stackAddresses(F, DL);
    DenseSet<Value *> ownAddresses = stackAddresses(F, DL, /*OwnOnly=*/true);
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
    DenseSet<AllocaInst *> stackFormalSlots(argSlots.begin(), argSlots.end());
    // The slot -O0 code keeps a pointer parameter in. Go may pass the address
    // of one of its stack variables to any function (docs/language.md §8.5),
    // directly or through another C function, whatever the parameter's color:
    // cptr as the default color is a guess. A word that holds something else
    // is harmless in the frame map.
    for (Instruction &I : F.getEntryBlock()) {
      auto *S = dyn_cast<StoreInst>(&I);
      if (!S || !isa<Argument>(S->getValueOperand()) || goPtrs.count(S->getValueOperand()))
        continue;
      auto *Slot = dyn_cast<AllocaInst>(S->getPointerOperand()->stripPointerCasts());
      if (Slot && Slot->getAllocatedType()->isPointerTy() && !Slot->isArrayAllocation() &&
          !isGptrColored(*Slot))
        stackFormalSlots.insert(Slot);
    }
    auto stackMemory = [&](Value *Addr) {
      Value *Base = getUnderlyingObject(Addr);
      if (stackDerived.count(Addr) || stackDerived.count(Base))
        return true;
      // A caller in this file, one the linker pairs with this copy of a weak
      // function, or Go (//go:noescape) may pass the address of a local whose
      // pointer fields hold addresses of other locals.
      if (isa<Argument>(Base))
        return !goPtrs.count(Base);
      if (auto *LI = dyn_cast<LoadInst>(Base))
        return stackFormalSlots.count(dyn_cast<AllocaInst>(
                   LI->getPointerOperand()->stripPointerCasts())) != 0;
      return false;
    };
    DenseSet<Value *> outPtrs = outFieldPointers(F, DL, stackMemory);
    outPtrs.insert(vectorElts.begin(), vectorElts.end());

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
    // Words that hold an address of this very frame. Only for them is a copy
    // to a place the map cannot follow an error (below): an argument, or what
    // a call returned, may be a stack address, but as well a C pointer, which
    // C++ keeps in small classes (references, iterators, handles) and copies
    // into objects all the time.
    DenseSet<std::pair<AllocaInst *, uint64_t>> ownWords;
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
        auto *Slot = dyn_cast<AllocaInst>(S->getPointerOperand()->stripPointerCasts());
        if (Slot && stackFormalSlots.count(Slot)) {
          tagWords(*S, Slot, {0});
          continue;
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
      if (ownAddresses.count(S->getValueOperand()) || (StoredBase && ownAddresses.count(StoredBase)))
        for (uint64_t Off : words)
          ownWords.insert({Slot, Off});
    }
    // Stack addresses kept as integers in a local uintptr_t (array): every
    // word, for the whole function (zeroed at entry like the others below).
    auto isStack = [&](Value *P) {
      int64_t Off = 0;
      Value *Base = GetPointerBaseWithConstantOffset(P, Off, DL);
      return stackDerived.count(P) || (Base && stackDerived.count(Base)) ||
             isa_and_nonnull<AllocaInst>(getUnderlyingObject(P));
    };
    for (AllocaInst *Slot : addressIntSlots(F, DL, isStack)) {
      SmallVector<uint64_t, 8> Words;
      for (uint64_t Off = 0; Off < DL.getTypeAllocSize(Slot->getAllocatedType()); Off += 8)
        Words.push_back(Off);
      tagWords(*Slot, Slot, Words);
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
    auto isOwn = [&](AllocaInst *Slot, uint64_t Off) {
      return ownWords.count({Slot, Off}) != 0;
    };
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
        bool AnyOwn = any_of(frameWords[Src], [&](uint64_t Off) { return isOwn(Src, Off); });
        if (!Size || SrcOffset < 0) {
          if (!AnyOwn)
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
        bool OverlapOwn = false;
        for (uint64_t Off : frameWords[Src]) {
          if (Off < Start || Off - Start >= Bytes)
            continue;
          if (Off - Start + 8 > Bytes) {
            if (!isOwn(Src, Off))
              continue;
            report_fatal_error("goc-stackmap: partial copy of a pointer word");
          }
          Overlap.push_back(Off);
          OverlapOwn |= isOwn(Src, Off);
        }
        if (Overlap.empty())
          continue;
        auto *Dst = dyn_cast_or_null<AllocaInst>(GetPointerBaseWithConstantOffset(
            Copy->getDest(), DstOffset, DL));
        if (!Dst || Dst->isArrayAllocation() || DstOffset < 0) {
          if (!OverlapOwn)
            continue;
          std::string Msg;
          raw_string_ostream OS(Msg);
          OS << "goc-stackmap: pointer-bearing frame copy has an untracked destination in "
             << F.getName() << ":" << *Copy;
          report_fatal_error(Twine(OS.str()));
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
          if (isOwn(Src, Off))
            Again |= ownWords.insert({Dst, Target}).second;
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

    // The values that get a root. A static alloca address is rbp+off:
    // rematerialize it at the use instead of storing it in the prologue;
    // morestack adjusts rbp (rematCrossSafepointUses runs after this loop).
    DenseSet<Instruction *> listed;
    for (auto &E : liveAt)
      listed.insert(E.second.begin(), E.second.end());
    SmallVector<Instruction *, 16> rooted;
    for (Instruction *V : sptr)
      if (listed.count(V) && !rematerializableFrameAddress(V, DL))
        rooted.push_back(V);
    DenseMap<Instruction *, AllocaInst *> roots = shareRootSlots(F, rooted, liveness);

    for (Instruction *V : rooted) {
      AllocaInst *Root = roots[V];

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
          if (AllocaInst *Root = roots.lookup(V); Root && !is_contained(args, Root))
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
