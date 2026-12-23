//===- SMRoots.cpp - stack maps: root records and frame-address remat -------===//
//
// IR rewrites shared by goc-stackmap and goc-reanchor: STACKMAP root records,
// placing the TLS g reads, frame-address rematerialization after safepoints and
// splitting allocas merged across reported roots.
//===----------------------------------------------------------------------===//

#include "Goc/Internal/StackMap.h"

using namespace llvm;

namespace goc::sm {


CallBase *stackmapBefore(Instruction *Safepoint) {
  for (Instruction *Prev = Safepoint->getPrevNode(); Prev;
       Prev = Prev->getPrevNode()) {
    if (Prev->isDebugOrPseudoInst())
      continue;
    auto *CB = dyn_cast<CallBase>(Prev);
    if (CB && CB->getIntrinsicID() == Intrinsic::experimental_stackmap)
      return CB;
    return nullptr;
  }
  return nullptr;
}

void ensureStackmapRoot(CallBase *Safepoint, Value *Root, uint64_t &NextId) {
  if (CallBase *SM = stackmapBefore(Safepoint)) {
    for (Value *Op : SM->args())
      if (Op == Root)
        return;
    SmallVector<Value *, 16> Args(SM->arg_begin(), SM->arg_end());
    Args.push_back(Root);
    IRBuilder<> B(SM);
    CallInst *New = B.CreateCall(SM->getCalledFunction(), Args);
    New->copyMetadata(*SM);
    SM->eraseFromParent();
    return;
  }
  Function *Decl = Intrinsic::getDeclaration(
      Safepoint->getModule(), Intrinsic::experimental_stackmap);
  IRBuilder<> B(Safepoint);
  B.CreateCall(Decl,
               {ConstantInt::get(B.getInt64Ty(), GocStackMapTag | NextId++),
                ConstantInt::get(B.getInt32Ty(), 0), Root});
}

// g is one value for the whole goroutine, so O3 folds its reads into one at
// the top of the function, which then holds a callee-saved register (or a
// spill slot) across every call. Reading it again is as cheap as a reload: a
// register move on arm64, one load from FS:-8 on amd64. So give each stretch
// of a block without a safepoint its own read, next to the first use. The
// loads of stack.lo / stack.hi stay where they are.
bool localizeTlsG(Function &F) {
  auto IsRead = [](Instruction &I) {
    auto *CI = dyn_cast<CallInst>(&I);
    const auto *IA = CI ? dyn_cast<InlineAsm>(CI->getCalledOperand()) : nullptr;
    return IA && (IA->getAsmString() == "movq %fs:-8, $0" || IA->getAsmString() == "mov $0, x28");
  };
  // The reads, and what is computed from g alone: casts and constant offsets.
  SetVector<Instruction *> Old;
  for (Instruction &I : instructions(F))
    if (IsRead(I))
      Old.insert(&I);
  if (Old.empty())
    return false;
  for (unsigned N = 0; N < Old.size(); ++N)
    for (User *U : Old[N]->users()) {
      auto *GEP = dyn_cast<GetElementPtrInst>(U);
      if (isa<IntToPtrInst, PtrToIntInst>(U) || (GEP && GEP->hasAllConstantIndices()))
        Old.insert(cast<Instruction>(U));
    }

  DenseMap<Instruction *, Instruction *> Fresh; // in the current stretch
  Instruction *Read = nullptr;
  std::function<Value *(Instruction *, Instruction *)> Copy = [&](Instruction *V,
                                                                  Instruction *At) -> Value * {
    Instruction *&C = IsRead(*V) ? Read : Fresh[V];
    if (C)
      return C;
    Instruction *New = V->clone();
    if (!IsRead(*V))
      New->setOperand(0, Copy(cast<Instruction>(V->getOperand(0)), At));
    New->insertBefore(At);
    // Copy may have grown Fresh: look the slot up again.
    return (IsRead(*V) ? Read : Fresh[V]) = New;
  };
  auto Rewrite = [&](Use &U, Instruction *At) {
    auto *V = dyn_cast<Instruction>(U.get());
    if (V && Old.count(V))
      U.set(Copy(V, At));
  };
  for (BasicBlock &BB : F) {
    Fresh.clear();
    Read = nullptr;
    for (Instruction &I : make_early_inc_range(BB)) {
      if (Old.count(&I) || isa<PHINode>(I))
        continue;
      for (Use &U : I.operands())
        Rewrite(U, &I);
      if (isSafepoint(I)) {
        Fresh.clear();
        Read = nullptr;
      }
    }
    for (BasicBlock *Succ : successors(&BB))
      for (PHINode &Phi : Succ->phis())
        for (unsigned K = 0; K < Phi.getNumIncomingValues(); ++K)
          if (Phi.getIncomingBlock(K) == &BB)
            Rewrite(Phi.getOperandUse(K), BB.getTerminator());
  }
  for (Instruction *I : reverse(Old))
    if (I->use_empty())
      I->eraseFromParent();
  return true;
}

// A pointer kept across a call as an integer (ptrtoint, or the [2 x i64]
// clang passes a small struct as) is invisible to the frame maps: the pointer
// itself looks dead at the call. Compute the integer again at each use behind
// a safepoint, so the pointer is what lives across it.
bool sinkPointerIntegers(Function &F) {
  SmallVector<Instruction *, 16> Work;
  auto FromPointer = [](Value *V) {
    while (auto *IV = dyn_cast<InsertValueInst>(V)) {
      if (isa<PtrToIntInst>(IV->getInsertedValueOperand()))
        return true;
      V = IV->getAggregateOperand();
    }
    return isa<PtrToIntInst>(V);
  };
  for (Instruction &I : instructions(F))
    if (isa<PtrToIntInst, InsertValueInst>(I) && FromPointer(&I))
      Work.push_back(&I);
  // Copy V, and the ptrtoint / insertvalue it is made of, before At.
  std::function<Value *(Value *, Instruction *)> Copy = [&](Value *V, Instruction *At) -> Value * {
    if (!isa<PtrToIntInst, InsertValueInst>(V))
      return V;
    Instruction *C = cast<Instruction>(V)->clone();
    if (isa<InsertValueInst>(V))
      for (Use &U : C->operands())
        U.set(Copy(U.get(), At));
    C->insertBefore(At);
    return C;
  };
  bool Changed = false;
  for (Instruction *I : Work) {
    // A block that enters a phi twice must bring one value.
    DenseMap<std::pair<User *, Instruction *>, Value *> PhiCopies;
    for (Use &U : make_early_inc_range(I->uses())) {
      auto *User = cast<Instruction>(U.getUser());
      if (isa<InsertValueInst>(User) && FromPointer(User))
        continue; // copied with its own uses
      Instruction *At = usePoint(U);
      if (!separatedBySafepoint(I, At))
        continue;
      Value *C = nullptr;
      if (isa<PHINode>(User)) {
        Value *&Shared = PhiCopies[{User, At}];
        if (!Shared)
          Shared = Copy(I, At);
        C = Shared;
      } else {
        C = Copy(I, At);
      }
      U.set(C);
      Changed = true;
    }
  }
  for (Instruction *I : reverse(Work))
    if (I->use_empty())
      I->eraseFromParent();
  return Changed;
}

// Frame-address rematerialization: a plain GEP of the alloca / byval
// argument at the use, which llc folds into addressing modes. Plain IR is not
// enough on its own: DAG/Machine CSE, LICM and the register allocator may
// still compute the LEA before the call and keep it in a callee-saved
// register or spill slot. goc-llc's GocFrameAddrFix pass repairs exactly
// those: after every call it re-derives each live callee-saved register /
// spill slot that holds RBP/RSP+const. realbody refuses a stock llc.
Value *rematFrameAddress(IRBuilder<> &B, Value *V, const DataLayout &DL) {
  Value *Addr = nullptr;
  int64_t Off = 0;
  if (auto Frame = pureFrameAddress(V, DL)) {
    Addr = Frame->first;
    Off = Frame->second;
  } else {
    // byval (and a constant GEP of it) is an address in this frame. llc
    // lowers a plain use to one prologue LEA; the *m asm recomputes it
    // from rbp at the use, after morestack.
    Value *Cur = V;
    while (Cur && !Addr) {
      if (auto *A = dyn_cast<Argument>(Cur)) {
        if (A->hasByValAttr())
          Addr = A;
        break;
      }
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
        break;
      APInt Acc(DL.getIndexSizeInBits(GEP->getPointerAddressSpace()), 0);
      if (!GEP->accumulateConstantOffset(DL, Acc))
        break;
      Off += Acc.getSExtValue();
      Cur = GEP->getPointerOperand();
    }
  }
  if (!Addr)
    return nullptr;
  Value *R = Addr;
  if (Off != 0)
    R = B.CreateInBoundsGEP(B.getInt8Ty(), Addr, B.getInt64(Off), "goc.fa");
  if (R->getType() != V->getType())
    R = B.CreatePointerBitCastOrAddrSpaceCast(R, V->getType());
  return R;
}

unsigned rematCrossSafepointUses(Value *V, const DataLayout &DL, Function &F) {
  if (!rematerializableFrameAddress(V, DL))
    return 0;
  auto *Def = dyn_cast<Instruction>(V);
  SmallVector<Use *, 16> uses;
  for (Use &U : V->uses())
    uses.push_back(&U);
  DenseMap<std::pair<PHINode *, BasicBlock *>, Value *> shared;
  unsigned n = 0;
  for (Use *U : uses) {
    auto *User = dyn_cast<Instruction>(U->getUser());
    if (!User || ignoreUse(User))
      continue;
    if (auto *CB = dyn_cast<CallBase>(User))
      if (CB->isInlineAsm())
        continue;
    Instruction *At = usePoint(*U);
    bool cross = false;
    if (Def) {
      cross = separatedBySafepoint(Def, At);
    } else if (At->getParent() != &F.getEntryBlock()) {
      cross = true;
    } else {
      for (const Instruction &I : F.getEntryBlock()) {
        if (&I == At)
          break;
        if (isSafepoint(I)) {
          cross = true;
          break;
        }
      }
    }
    if (!cross)
      continue;
    Value *R = nullptr;
    if (auto *Phi = dyn_cast<PHINode>(User)) {
      BasicBlock *Inc = Phi->getIncomingBlock(U->getOperandNo());
      auto Key = std::make_pair(Phi, Inc);
      R = shared.lookup(Key);
      if (!R) {
        IRBuilder<> B(Inc->getTerminator());
        R = rematFrameAddress(B, V, DL);
        shared[Key] = R;
      }
    } else {
      IRBuilder<> B(At);
      R = rematFrameAddress(B, V, DL);
    }
    if (!R)
      report_fatal_error("goc-stackmap: frame address did not rematerialize");
    U->set(R);
    ++n;
  }
  return n;
}

// llc's StackColoring merges allocas whose lifetime.start/end ranges are
// disjoint (-no-stack-slot-sharing only covers spill slots). A frame word
// that realbody reports as a pointer slot must keep its own slot: a merged
// object carries the other alloca's name in the post-PEI MIR (realbody then
// cannot find it) and can hold a scalar while the map calls it a pointer.
// The leaq asm hid most such loads from realbody's check; with plain GEPs
// they are visible, so drop the markers of every alloca realbody may report:
// frame-word-tagged allocas and allocas that receive a pointer or sptr store.
bool unmergeReportedAllocas(Function &F) {
  DenseSet<AllocaInst *> keep;
  auto slots = goc::slotMap(F);
  auto tagged = [&](const Instruction &I) {
    if (AllocaInst *AI = goc::frameWordsSlot(slots, I.getMetadata("goc.frame.words")))
      keep.insert(AI);
  };
  for (Instruction &I : instructions(F)) {
    tagged(I);
    if (auto *AI = dyn_cast<AllocaInst>(&I))
      if (AI->getMetadata("goc.frame.words"))
        keep.insert(AI);
    auto *St = dyn_cast<StoreInst>(&I);
    if (!St)
      continue;
    Value *Val = St->getValueOperand();
    auto *VI = dyn_cast<Instruction>(Val);
    if (!Val->getType()->isPointerTy() && !(VI && isSptrColored(*VI)))
      continue;
    if (auto *AI = dyn_cast<AllocaInst>(getUnderlyingObject(St->getPointerOperand())))
      keep.insert(AI);
  }
  if (keep.empty())
    return false;
  SmallVector<IntrinsicInst *, 16> dead;
  for (Instruction &I : instructions(F))
    if (auto *II = dyn_cast<IntrinsicInst>(&I))
      if (II->getIntrinsicID() == Intrinsic::lifetime_start ||
          II->getIntrinsicID() == Intrinsic::lifetime_end)
        if (auto *AI = dyn_cast<AllocaInst>(getUnderlyingObject(II->getArgOperand(1))))
          if (keep.count(AI))
            dead.push_back(II);
  for (IntrinsicInst *II : dead)
    II->eraseFromParent();
  return !dead.empty();
}
} // namespace goc::sm
