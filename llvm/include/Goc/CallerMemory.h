//===- Goc/CallerMemory.h - loads from memory-passed arguments --*- C++ -*-===//
//
// A pointer that Go passes to C may be the address of a Go stack variable
// (docs/language.md §8.5). When it is passed in memory, in a stack argument
// or in a struct passed by value, the caller's frame map keeps that memory
// right, but not the copy this function loaded: a callee-saved register or a
// spill slot that holds it across a call is a possible frame address, like a
// pointer argument in a register.
#ifndef GOC_CALLER_MEMORY_H
#define GOC_CALLER_MEMORY_H

#include "Goc/SlotMD.h"

#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineMemOperand.h"
#include "llvm/CodeGen/PseudoSourceValue.h"

namespace goc {

inline bool isCallerArgMemory(const llvm::MachineMemOperand &MMO, const llvm::MachineFrameInfo &MFI,
                              const llvm::DenseSet<const llvm::Value *> &Structs) {
  using namespace llvm;
  if (auto *PSV = dyn_cast_or_null<FixedStackPseudoSourceValue>(MMO.getPseudoValue())) {
    int FI = PSV->getFrameIndex();
    // The other fixed objects, the callee-saved registers, are below.
    return MFI.isFixedObjectIndex(FI) && MFI.getObjectOffset(FI) >= 0;
  }
  const Value *V = MMO.getValue();
  return V && !Structs.empty() && Structs.count(getUnderlyingObject(V, 0));
}

} // namespace goc

#endif
