//===- CERewrite.cpp - colors: where a store goes, what a value names --===//
//
// Helpers of checkEscapesAndMix (CECheck.cpp) and the color report. The
// implicit uptr encodes and decodes that lived here are gone: escaping C
// locals move to the shadow stack (CEShadow.cpp) and need none.

#include "Goc/Internal/ColorEscape.h"

using namespace llvm;

namespace goc::ce {

bool isStackDest(Value *Dest, ColorEscapeState &S) {
  if (isStackLocation(Dest))
    return true;
  return provenStackActual(Dest, S.StackOnlyFormals);
}

bool isEscapingDest(Value *Dest, ColorEscapeState &S) {
  if (isGlobalLocation(Dest))
    return true;
  if (isStackDest(Dest, S))
    return false;
  // Non-stack, non-global: treat as heap-like (malloc object, param memory).
  Value *Base = Dest->stripPointerCasts();
  if (auto *II = dyn_cast<IntrinsicInst>(Dest))
    if (II->getIntrinsicID() == Intrinsic::ptr_annotation)
      Base = II->getArgOperand(0)->stripPointerCasts();
  if (auto *GEP = dyn_cast<GEPOperator>(Base))
    Base = GEP->getPointerOperand()->stripPointerCasts();
  // Pointer loaded from somewhere / argument → assume may be heap.
  if (isa<Argument>(Base) || isa<LoadInst>(Base) || isa<CallBase>(Base))
    return true;
  return true; // conservative
}

const GEPOperator *pointerFieldGEP(Value *Address) {
  if (auto *II = dyn_cast<IntrinsicInst>(Address))
    if (II->getIntrinsicID() == Intrinsic::ptr_annotation)
      Address = II->getArgOperand(0);
  // stripPointerCasts also removes zero-offset GEPs. Field zero is still a
  // distinct storage field (JSStackFrame.prev_frame, JSValueLink.next): losing
  // it made an encoded write look like a raw pointer load on the next read.
  if (auto *GEP = dyn_cast<GEPOperator>(Address))
    return GEP;
  Address = Address->stripPointerCasts();
  return dyn_cast<GEPOperator>(Address);
}

std::string pointerFieldKey(Value *Address) {
  const auto *GEP = pointerFieldGEP(Address);
  if (!GEP || !GEP->getSourceElementType()->isStructTy())
    return {};

  std::string Key;
  raw_string_ostream OS(Key);
  GEP->getSourceElementType()->print(OS);
  OS << ':';
  for (unsigned I = 1; I < GEP->getNumOperands(); ++I) {
    auto *CI = dyn_cast<ConstantInt>(GEP->getOperand(I));
    if (CI)
      OS << CI->getSExtValue();
    else
      OS << '*';
    OS << '.';
  }
  OS.flush();
  return Key;
}

bool mayDirectlyNameStack(Value *V, DenseSet<Value *> &Seen) {
  V = V->stripPointerCasts();
  if (isa<AllocaInst>(V))
    return true;
  if (!Seen.insert(V).second)
    return false;
  if (auto *GEP = dyn_cast<GEPOperator>(V))
    return mayDirectlyNameStack(GEP->getPointerOperand(), Seen);
  if (auto *Sel = dyn_cast<SelectInst>(V))
    return mayDirectlyNameStack(Sel->getTrueValue(), Seen) ||
           mayDirectlyNameStack(Sel->getFalseValue(), Seen);
  if (auto *Phi = dyn_cast<PHINode>(V)) {
    for (Value *In : Phi->incoming_values())
      if (mayDirectlyNameStack(In, Seen))
        return true;
  }
  return false; // do not mistake a heap pointer loaded from a local for &local
}

// A static helper may return a pointer borrowed from a caller-owned stack
// object (dtoa_malloc's temporary arithmetic is one example). That is not a
// local-object escape: every callsite of its source formal was proven to pass
// an alloca, and the caller frame outlives this helper's return. An explicitly
// annotated sptr formal or any pointer derived from this function's own alloca
// is still rejected below.
bool borrowedFromStackFormal(Value *V, ColorEscapeState &S,
                                    DenseSet<Value *> &Seen, bool ThroughMemory) {
  V = V->stripPointerCasts();
  if (auto *A = dyn_cast<Argument>(V))
    return S.StackOnlyFormals.count(A);
  if (!Seen.insert(V).second)
    return false;
  if (auto *GEP = dyn_cast<GEPOperator>(V))
    return borrowedFromStackFormal(GEP->getPointerOperand(), S, Seen, ThroughMemory);
  auto *LI = dyn_cast<LoadInst>(V);
  if (!LI)
    return false;
  auto *Slot = dyn_cast<AllocaInst>(LI->getPointerOperand()->stripPointerCasts());
  // A pointer read out of the caller's object (ThroughMemory) is borrowed
  // from it too; without, only the -O0 slots of this function are followed.
  if (!Slot)
    return ThroughMemory &&
           borrowedFromStackFormal(LI->getPointerOperand(), S, Seen, ThroughMemory);
  if (!Slot->getAllocatedType()->isPointerTy())
    return false;
  bool HasStore = false;
  for (User *U : Slot->users()) {
    auto *Store = dyn_cast<StoreInst>(U);
    if (!Store || Store->getPointerOperand()->stripPointerCasts() != Slot)
      continue;
    HasStore = true;
    if (!borrowedFromStackFormal(Store->getValueOperand(), S, Seen, ThroughMemory))
      return false;
  }
  return HasStore;
}

// TU-level defaults describe the common case, not a promise that a local
// pointer variable never holds a stack address. A default-colored stack slot
// that is given the address of a local still on the goroutine stack keeps a
// raw sptr, so the frame map adjusts it. Returns whether a slot changed.
bool recolorStackSlots(Module &M, ColorEscapeState &S) {
  bool Changed = false;
  for (Function &F : M) {
    if (F.isDeclaration())
      continue;
    for (Instruction &I : instructions(F)) {
      auto *SI = dyn_cast<StoreInst>(&I);
      if (!SI || !SI->getValueOperand()->getType()->isPointerTy())
        continue;
      auto *Slot = dyn_cast<AllocaInst>(SI->getPointerOperand()->stripPointerCasts());
      if (!Slot || !S.DefaultColoredSlots.count(Slot))
        continue;
      Value *Val = SI->getValueOperand();
      DenseSet<Value *> Direct, Borrowed;
      if (!mayDirectlyNameStack(Val, Direct) && !borrowedFromStackFormal(Val, S, Borrowed))
        continue;
      S.DefaultColoredSlots.erase(Slot);
      S.SlotColor.erase(Slot);
      PtrInfo &VI = S.info(Val);
      auto &SlotInfo = S.info(Slot);
      SlotInfo.Declared = Color::Auto;
      SlotInfo.Refined = Color::SPtr;
      SlotInfo.StackProv = true;
      SlotInfo.HeapProv = VI.HeapProv;
      for (User *U : Slot->users())
        if (auto *LI = dyn_cast<LoadInst>(U)) {
          auto &L = S.info(LI);
          L.Declared = Color::Auto;
          L.Refined = Color::SPtr;
          L.StackProv = true;
          L.HeapProv = VI.HeapProv;
          L.EncodedUPtr = false;
          L.DynamicUPtr = false;
        }
      Changed = true;
    }
  }
  return Changed;
}

} // namespace goc::ce
