//===- SMPointers.cpp - pointer classes for goc-stackmap --------------===//
//
// Which values and frame words goc-stackmap treats as pointers besides the
// colored stack addresses: Go pointers (gptr, docs/design/runtime.md §3),
// pointer fields of frame objects a callee may fill, and pointers read back
// from them or from stack memory (docs/language.md §8.4).

#include "Goc/Internal/StackMap.h"

#include "llvm/Analysis/VectorUtils.h"

using namespace llvm;

namespace goc::sm {

// V, or a field / element address of a value in Set.
bool derivedFrom(Value *V, const DenseSet<Value *> &Set) {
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
DenseSet<Value *> goPointers(Function &F) {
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
void pointerWords(Type *Ty, const DataLayout &DL, uint64_t Base,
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
bool addressEscapes(AllocaInst *AI) {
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
bool opaquePointerValue(Value *V) {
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
DenseSet<Value *>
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
      // A dynamic-alloca scope slot is handed to the pool helpers, but holds
      // a pool header or a malloc block (runtime.md §5), never a frame
      // address: a shadow frame found again from its scope is not one.
      if (!AI || !AI->isStaticAlloca() || AI->isArrayAllocation() || Off < 0 ||
          AI->getMetadata("goc.root") || AI->getMetadata("goc.dynscope"))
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
  // What such a pointer points to may be stack memory again: a lambda holds the
  // address of a lambda that holds the address of a local. And it may pass
  // through a local variable or struct (Holds): stored there, or copied there
  // with the struct it is a field of.
  auto local = [&](Value *Addr) -> AllocaInst * {
    auto *AI = dyn_cast<AllocaInst>(getUnderlyingObject(Addr));
    return AI && AI->isStaticAlloca() && !AI->getMetadata("goc.root") &&
                   !AI->getMetadata("goc.dynscope")
               ? AI
               : nullptr;
  };
  DenseSet<const AllocaInst *> Holds;
  auto stackMemory = [&](Value *Addr) {
    if (auto *AI = local(Addr))
      return Holds.count(AI) != 0;
    return StackMemory(Addr) || derivedFrom(Addr, Out);
  };
  bool Changed;
  do {
    Changed = false;
    for (Instruction &I : instructions(F)) {
      AllocaInst *To = nullptr;
      if (auto *S = dyn_cast<StoreInst>(&I)) {
        if (derivedFrom(S->getValueOperand(), Out))
          To = local(S->getPointerOperand());
      } else if (auto *Copy = dyn_cast<MemTransferInst>(&I)) {
        if (stackMemory(Copy->getSource()))
          To = local(Copy->getDest());
      }
      if (To && Holds.insert(To).second)
        Changed = true;
      if (!I.getType()->isPointerTy() || isa<AllocaInst>(I) || Out.count(&I))
        continue;
      bool In = false;
      if (auto *LI = dyn_cast<LoadInst>(&I))
        In = stackMemory(LI->getPointerOperand());
      else if (auto *GEP = dyn_cast<GetElementPtrInst>(&I))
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

// The pointer an integer is the address of: ptrtoint(P), plus or minus a
// small constant, with low tag bits or-ed in, or aligned down. Such a value
// is never a small integer, so the runtime's "invalid pointer" check cannot
// trip on it.
static Value *addressOfInt(Value *V) {
  for (unsigned D = 0; D < 8; ++D) {
    if (auto *P = dyn_cast<PtrToIntOperator>(V))
      return P->getPointerOperand();
    auto *BO = dyn_cast<BinaryOperator>(V);
    auto *C = BO ? dyn_cast<ConstantInt>(BO->getOperand(1)) : nullptr;
    if (!C || C->getValue().abs().ugt(4096))
      return nullptr;
    unsigned Op = BO->getOpcode();
    bool Keeps = Op == Instruction::Add || Op == Instruction::Sub ||
                 (Op == Instruction::Or && !C->isNegative()) ||
                 (Op == Instruction::And && C->isNegative());
    if (!Keeps)
      return nullptr;
    V = BO->getOperand(0);
  }
  return nullptr;
}

// A uintptr_t local (i64, or an array of at most 64) that holds stack
// addresses: all its words go into the frame map, so copystack moves them like
// any pointer word (only values inside the old stack). That is safe only if
// every word holds 0 or such an address, never a small integer the runtime
// rejects or a Go heap address the collector would chase: the slot must not
// escape, and every store into it must be 0 or the integer form of a stack
// address. Optimized code often keeps such values in registers instead,
// where goc-frameaddr-fix repairs them; this covers the ones in memory.
SmallVector<AllocaInst *, 4> addressIntSlots(Function &F, const DataLayout &DL,
                                             function_ref<bool(Value *)> IsStack) {
  SmallVector<AllocaInst *, 4> Out;
  auto *I64 = Type::getInt64Ty(F.getContext());
  for (Instruction &I : instructions(F)) {
    auto *AI = dyn_cast<AllocaInst>(&I);
    if (!AI || !AI->isStaticAlloca() || AI->isArrayAllocation() || AI->getMetadata("goc.root"))
      continue;
    Type *Ty = AI->getAllocatedType();
    auto *Arr = dyn_cast<ArrayType>(Ty);
    uint64_t N = Ty == I64 ? 1 : (Arr && Arr->getElementType() == I64 ? Arr->getNumElements() : 0);
    if (N == 0 || N > 64)
      continue;
    bool Ok = true, AnyStack = false;
    SmallPtrSet<Value *, 8> Seen{AI};
    SmallVector<Value *, 8> Work{AI};
    while (Ok && !Work.empty()) {
      Value *V = Work.pop_back_val();
      for (User *U : V->users()) {
        // Element addresses, and SROA's select/phi between split slots.
        if (isa<GetElementPtrInst>(U) || isa<SelectInst>(U) || isa<PHINode>(U)) {
          if (Seen.insert(U).second)
            Work.push_back(U);
          continue;
        }
        if (isa<LoadInst>(U))
          continue;
        if (auto *II = dyn_cast<IntrinsicInst>(U); II && II->isLifetimeStartOrEnd())
          continue;
        auto *S = dyn_cast<StoreInst>(U);
        if (!S || S->getPointerOperand() != V || S->getValueOperand()->getType() != I64) {
          Ok = false; // escapes: a call, a memcpy, a stored address, a narrow store
          break;
        }
        Value *Val = S->getValueOperand();
        if (auto *C = dyn_cast<ConstantInt>(Val); C && C->isZero())
          continue;
        Value *P = addressOfInt(Val);
        if (!P || !IsStack(P)) {
          Ok = false;
          break;
        }
        AnyStack = true;
      }
    }
    if (Ok && AnyStack)
      Out.push_back(AI);
  }
  return Out;
}

// -O2 and up may gather pointers in a vector (SLP: the same pointer stored in
// several fields) and keep it across a call. No frame map and no register
// repair looks into a vector. Uses behind a safepoint take one rebuilt there
// from its elements. They go to Out, to get a root slot each: a vector
// rebuilt from the same scalars without a reload is the same value to
// MachineCSE, which would bring the old one back.
bool splitPointerVectors(Function &F, SmallVectorImpl<Value *> &Out) {
  SmallVector<Instruction *, 4> Vectors;
  SmallVector<Instruction *, 16> Safepoints;
  for (Instruction &I : instructions(F)) {
    auto *VT = dyn_cast<FixedVectorType>(I.getType());
    if (VT && VT->getElementType()->isPointerTy())
      Vectors.push_back(&I);
    else if (isSafepoint(I))
      Safepoints.push_back(&I);
  }
  bool Changed = false;
  for (Instruction *V : Vectors) {
    SmallVector<Use *, 4> Uses;
    for (Use &U : V->uses()) {
      CrossCallLiveness L(V, {usePoint(U)});
      if (any_of(Safepoints, [&](Instruction *S) { return S != V && L.liveAcross(S); }))
        Uses.push_back(&U);
    }
    if (Uses.empty())
      continue;
    Changed = true;
    auto *VT = cast<FixedVectorType>(V->getType());
    IRBuilder<> After(isa<PHINode>(V) ? &*V->getParent()->getFirstInsertionPt() : V->getNextNode());
    SmallVector<Value *, 8> Elts;
    for (unsigned I = 0; I < VT->getNumElements(); ++I) {
      Value *E = findScalarElement(V, I);
      if (!E)
        E = After.CreateExtractElement(V, I, "goc.vec.elt");
      Out.push_back(E);
      Elts.push_back(E);
    }
    for (Use *U : Uses) {
      IRBuilder<> B(usePoint(*U));
      Value *New = PoisonValue::get(VT);
      for (unsigned I = 0; I < Elts.size(); ++I)
        New = B.CreateInsertElement(New, Elts[I], I);
      U->set(New);
    }
  }
  return Changed;
}

} // namespace goc::sm
