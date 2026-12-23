//===- CxxVarArgs.cpp - goc-cxx: 16-byte variadic arguments on amd64 --===//
//
// The x86-64 ABI puts a long double, or a struct with 16-byte alignment, at
// an address that is a multiple of 16 in the argument area, and va_arg rounds
// its pointer up to find it. That relies on a stack pointer that is a multiple
// of 16 at every call. Go's is a multiple of 8, so the caller, which knows
// offsets from its stack pointer, and va_arg, which rounds an address, may
// disagree by 8 bytes.
//
// Here such arguments take the next multiple of 8, on both sides:
//   caller  a variadic x86_fp80 becomes a byval copy, which has an alignment
//           of its own; it and every other variadic byval argument get 8;
//   va_arg  clang's rounding, ptrmask(gep(load overflow_arg_area, A-1), -A),
//           is dropped, and what reads through the pointer expects 8.
// Every variadic function and caller is compiled by goc, so they agree.
//
// Not covered: a vector variadic argument that finds no SSE register left.
//===----------------------------------------------------------------------===//

#include "CxxInternal.h"

#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Module.h"
#include "llvm/TargetParser/Triple.h"

using namespace llvm;

namespace goc::cxx {
namespace {

constexpr uint64_t Slot = 8;

void lowerCall(CallBase &CB) {
  const DataLayout &DL = CB.getModule()->getDataLayout();
  LLVMContext &C = CB.getContext();
  for (unsigned I = CB.getFunctionType()->getNumParams(); I < CB.arg_size(); ++I) {
    Value *Arg = CB.getArgOperand(I);
    if (CB.isByValArgument(I)) {
      if (CB.getParamAlign(I).valueOrOne() > Align(Slot)) {
        CB.removeParamAttr(I, Attribute::Alignment);
        CB.addParamAttr(I, Attribute::getWithAlignment(C, Align(Slot)));
      }
      continue;
    }
    if (!Arg->getType()->isX86_FP80Ty())
      continue;
    BasicBlock &Entry = CB.getFunction()->getEntryBlock();
    IRBuilder<> EB(&Entry, Entry.getFirstInsertionPt());
    AllocaInst *Copy = EB.CreateAlloca(Arg->getType());
    IRBuilder<>(&CB).CreateStore(Arg, Copy);
    CB.setArgOperand(I, Copy);
    Type *Bytes = ArrayType::get(Type::getInt8Ty(C), DL.getTypeAllocSize(Arg->getType()));
    AttrBuilder AB(C);
    AB.addByValAttr(Bytes);
    AB.addAlignmentAttr(Align(Slot));
    CB.setAttributes(CB.getAttributes()
                         .removeParamAttributes(C, I)
                         .addParamAttributes(C, I, AB));
  }
}

// The pointer that II rounds up, if II is the rounding in clang's va_arg.
Value *roundedArea(IntrinsicInst &II) {
  if (II.getIntrinsicID() != Intrinsic::ptrmask)
    return nullptr;
  auto *Mask = dyn_cast<ConstantInt>(II.getArgOperand(1));
  auto *Up = dyn_cast<GetElementPtrInst>(II.getArgOperand(0));
  if (!Mask || !Up || Up->getNumIndices() != 1 || !Up->getSourceElementType()->isIntegerTy(8))
    return nullptr;
  auto *By = dyn_cast<ConstantInt>(Up->getOperand(1));
  int64_t A = -Mask->getSExtValue();
  if (!By || A <= int64_t(Slot) || By->getSExtValue() != A - 1)
    return nullptr;
  auto *L = dyn_cast<LoadInst>(Up->getPointerOperand());
  auto *Field = L ? dyn_cast<GetElementPtrInst>(L->getPointerOperand()) : nullptr;
  auto *ST = Field ? dyn_cast<StructType>(Field->getSourceElementType()) : nullptr;
  if (!ST || !ST->hasName() || !ST->getName().starts_with("struct.__va_list_tag") ||
      Field->getNumIndices() != 2)
    return nullptr;
  auto *Index = dyn_cast<ConstantInt>(Field->getOperand(2));
  if (!Index || Index->getZExtValue() != 2)
    return nullptr;
  return L;
}

// Everything that reads through P may expect no more than Slot.
void lowerAlignment(Value *P) {
  SmallVector<Value *, 8> Work{P};
  SmallPtrSet<Value *, 16> Seen;
  while (!Work.empty()) {
    Value *V = Work.pop_back_val();
    if (!Seen.insert(V).second)
      continue;
    for (Use &U : V->uses()) {
      auto *I = cast<Instruction>(U.getUser());
      if (auto *L = dyn_cast<LoadInst>(I)) {
        L->setAlignment(std::min(L->getAlign(), Align(Slot)));
      } else if (auto *S = dyn_cast<StoreInst>(I)) {
        if (S->getPointerOperand() == V)
          S->setAlignment(std::min(S->getAlign(), Align(Slot)));
      } else if (auto *MI = dyn_cast<MemIntrinsic>(I)) {
        if (MI->getRawDest() == V)
          MI->setDestAlignment(std::min(MI->getDestAlign().valueOrOne(), Align(Slot)));
        if (auto *MT = dyn_cast<MemTransferInst>(MI); MT && MT->getRawSource() == V)
          MT->setSourceAlignment(std::min(MT->getSourceAlign().valueOrOne(), Align(Slot)));
      } else if (isa<GetElementPtrInst, PHINode, SelectInst>(I)) {
        Work.push_back(I);
      }
    }
  }
}

} // namespace

void lowerVarArgs(Module &M) {
  if (Triple(M.getTargetTriple()).getArch() != Triple::x86_64)
    return;
  SmallVector<CallBase *, 16> Calls;
  SmallVector<IntrinsicInst *, 8> Masks;
  for (Function &F : M)
    for (Instruction &I : instructions(F)) {
      if (auto *II = dyn_cast<IntrinsicInst>(&I))
        Masks.push_back(II);
      else if (auto *CB = dyn_cast<CallBase>(&I); CB && CB->getFunctionType()->isVarArg())
        Calls.push_back(CB);
    }
  for (CallBase *CB : Calls)
    lowerCall(*CB);
  for (IntrinsicInst *II : Masks)
    if (Value *Area = roundedArea(*II)) {
      lowerAlignment(II);
      II->replaceAllUsesWith(Area);
      II->eraseFromParent();
    }
}

} // namespace goc::cxx
