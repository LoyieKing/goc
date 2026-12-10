//===- SMPointers.cpp - pointer classes for goc-stackmap --------------===//
//
// Which values and frame words goc-stackmap treats as pointers besides the
// colored stack addresses: Go pointers (gptr, docs/design/runtime.md §3),
// pointer fields of frame objects a callee may fill, and pointers read back
// from them or from stack memory (docs/language.md §8.4).

#include "Goc/Internal/StackMap.h"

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

} // namespace goc::sm
