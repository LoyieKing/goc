//===- ArgumentWords.cpp - pointer words of a call's stack arguments ------===//
//
// Which words of the outgoing argument area hold pointers. The callee's frame
// does not own them, so the caller's map at the call has to list them.
//===----------------------------------------------------------------------===//

#include "Goc/Internal/StackMap.h"

#include "llvm/IR/Operator.h"

using namespace llvm;

namespace goc::sm {

// Byte offsets of the pointer fields of a struct passed by value. A union
// word is left out: it may hold a small integer, which Go rejects in a map.
void structPointerWords(Type *T, const DataLayout &DL, uint64_t Base,
                        SmallVectorImpl<uint64_t> &Out) {
  if (T->isPointerTy()) {
    Out.push_back(Base);
  } else if (auto *ST = dyn_cast<StructType>(T)) {
    if (ST->hasName() && ST->getName().starts_with("union."))
      return;
    const StructLayout *SL = DL.getStructLayout(ST);
    for (unsigned I = 0, E = ST->getNumElements(); I != E; ++I)
      structPointerWords(ST->getElementType(I), DL, Base + SL->getElementOffset(I), Out);
  } else if (auto *AT = dyn_cast<ArrayType>(T)) {
    uint64_t Size = DL.getTypeAllocSize(AT->getElementType());
    for (uint64_t I = 0, E = std::min<uint64_t>(AT->getNumElements(), 4096); I != E; ++I)
      structPointerWords(AT->getElementType(), DL, Base + I * Size, Out);
  }
}

// The words of [Addr, Addr+Size) that hold pointers, from the type of the
// memory: a local's, or the struct a GEP on the way indexes. False: unknown.
static bool memoryPointerWords(Value *Addr, uint64_t Size, const DataLayout &DL,
                               SmallVectorImpl<uint64_t> &Out) {
  Type *T = nullptr;
  int64_t Off = 0;
  for (Value *At = Addr;;) {
    if (auto *A = dyn_cast<AllocaInst>(At)) {
      T = A->getAllocatedType();
      break;
    }
    auto *G = dyn_cast<GEPOperator>(At);
    APInt Step(DL.getIndexTypeSizeInBits(At->getType()), 0);
    if (!G || !G->accumulateConstantOffset(DL, Step))
      break;
    Off += Step.getSExtValue();
    At = G->getPointerOperand();
    if (G->getSourceElementType()->isAggregateType()) {
      int64_t Rest = 0; // a local below says more
      if (!isa_and_nonnull<AllocaInst>(GetPointerBaseWithConstantOffset(At, Rest, DL))) {
        T = G->getSourceElementType();
        break;
      }
    }
  }
  if (!T || Off < 0 || !(T->isAggregateType() || T->isPointerTy()))
    return false;
  SmallVector<uint64_t, 4> All;
  structPointerWords(T, DL, 0, All);
  for (uint64_t W : All)
    if (W >= uint64_t(Off) && W + 8 <= uint64_t(Off) + Size)
      Out.push_back(W - Off);
  return true;
}

// The words of V, a struct Clang passes as integers (i64, i128, [N x i64]),
// that hold pointers. The type does not say. markAddressWords left what the
// front end's IR showed; else where the value comes from does: a load from a
// struct local, or (after SROA) insertvalue of ptrtoint. Failing that, the
// callee stores its parameter into a local of the struct type.
static void coercedPointerWords(const CallBase &CB, unsigned ArgNo, const DataLayout &DL,
                                SmallVectorImpl<uint64_t> &Out) {
  if (Attribute A = CB.getParamAttr(ArgNo, goc::PtrWordsAttr); A.isValid()) {
    SmallVector<StringRef, 4> Words;
    A.getValueAsString().split(Words, ',', -1, /*KeepEmpty=*/false);
    for (StringRef W : Words)
      if (uint64_t At; !W.getAsInteger(10, At))
        Out.push_back(At);
    return;
  }
  Value *V = CB.getArgOperand(ArgNo);
  uint64_t Size = DL.getTypeAllocSize(V->getType()).getFixedValue();
  if (auto *LI = dyn_cast<LoadInst>(V);
      LI && memoryPointerWords(LI->getPointerOperand(), Size, DL, Out))
    return;
  if (isa<PtrToIntInst>(V)) {
    Out.push_back(0);
    return;
  }
  bool Inserted = false;
  for (Value *At = V; auto *IV = dyn_cast<InsertValueInst>(At); At = IV->getAggregateOperand()) {
    Inserted = true;
    if (IV->getNumIndices() == 1 && isa<PtrToIntInst>(IV->getInsertedValueOperand()))
      Out.push_back(8 * uint64_t(IV->getIndices()[0]));
  }
  if (Inserted && !Out.empty())
    return;
  const Function *F = CB.getCalledFunction();
  if (!F || F->isDeclaration() || ArgNo >= F->arg_size())
    return;
  for (const User *U : F->getArg(ArgNo)->users())
    if (auto *S = dyn_cast<StoreInst>(U); S && S->getValueOperand() == F->getArg(ArgNo))
      if (memoryPointerWords(const_cast<Value *>(S->getPointerOperand()), Size, DL, Out))
        return;
}

// AAPCS64 (linux triple) placement of a call's arguments, restricted to what
// Clang emits for C after its own ABI lowering: x0-x7, v0-v7, then 8-byte
// stack slots (16-byte for 16-byte-aligned types). sret goes in x8. A
// composite that does not fit closes its register bank (C.11, C.13).
// GocA64CallFrame moves the outgoing area 16 bytes up (the LR slot Go
// unwinds through), so offsets from SP start at 16.
static bool outgoingPointerWordsA64(const CallBase &CB, const DataLayout &DL,
                                    SmallVectorImpl<int64_t> &Offsets) {
  constexpr int64_t LRArea = 16;
  unsigned GPR = 0, FPR = 0;
  uint64_t Stack = 0;
  auto onStack = [&](uint64_t Size, uint64_t Align) {
    Stack = alignTo(Stack, std::max<uint64_t>(8, Align));
    uint64_t At = Stack;
    Stack += alignTo(Size, 8);
    return At;
  };
  auto coerced = [&](unsigned ArgNo, uint64_t At) {
    SmallVector<uint64_t, 2> Words;
    coercedPointerWords(CB, ArgNo, DL, Words);
    for (uint64_t W : Words)
      Offsets.push_back(LRArea + int64_t(At + W));
  };
  auto isFP = [](Type *T) {
    return T->isHalfTy() || T->isBFloatTy() || T->isFloatTy() || T->isDoubleTy() ||
           T->isFP128Ty() || T->isVectorTy();
  };
  for (unsigned I = 0; I < CB.arg_size(); ++I) {
    Type *T = CB.getArgOperand(I)->getType();
    if (T->isMetadataTy())
      continue; // an intrinsic's operand, not passed anywhere
    if (CB.paramHasAttr(I, Attribute::StructRet))
      continue; // x8
    if (CB.isByValArgument(I) || CB.paramHasAttr(I, Attribute::InAlloca) ||
        CB.paramHasAttr(I, Attribute::Preallocated))
      return false;
    uint64_t Size = DL.getTypeAllocSize(T).getFixedValue();
    uint64_t Align = DL.getABITypeAlign(T).value();
    if (T->isPointerTy() || (T->isIntegerTy() && T->getIntegerBitWidth() <= 64)) {
      if (GPR < 8) {
        ++GPR;
        continue;
      }
      uint64_t At = onStack(8, 8);
      if (T->isPointerTy())
        Offsets.push_back(LRArea + int64_t(At));
      else if (T->isIntegerTy(64))
        coerced(I, At);
      continue;
    }
    if (T->isIntegerTy(128)) {
      GPR = alignTo(GPR, 2);
      if (GPR + 2 <= 8) {
        GPR += 2;
        continue;
      }
      GPR = 8;
      coerced(I, onStack(16, 16));
      continue;
    }
    if (isFP(T) && Size <= 16) {
      if (FPR < 8) {
        ++FPR;
        continue;
      }
      onStack(Size, Align);
      continue;
    }
    if (auto *A = dyn_cast<ArrayType>(T)) {
      Type *E = A->getElementType();
      uint64_t N = A->getNumElements();
      if (isFP(E) && N >= 1 && N <= 4) { // HFA / HVA
        if (FPR + N <= 8) {
          FPR += N;
          continue;
        }
        FPR = 8;
        onStack(Size, Align);
        continue;
      }
      if (E->isIntegerTy() && Size <= 16) {
        if (Align >= 16)
          GPR = alignTo(GPR, 2);
        uint64_t Words = alignTo(Size, 8) / 8;
        if (GPR + Words <= 8) {
          GPR += Words;
          continue;
        }
        GPR = 8;
        coerced(I, onStack(Size, Align));
        continue;
      }
    }
    return false;
  }
  return true;
}

// SysV x86-64 placement of a call's arguments, restricted to what Clang emits
// for C after its own ABI lowering. Collects the byte offsets (from SP at the
// call) of stack-passed pointer arguments. A C callee reads them from its
// incoming area, which physically belongs to the caller's frame; if the callee
// grows the goroutine stack in its prologue, only the caller's map at this call
// can tell the runtime that those words hold (possibly stack) pointers.
bool outgoingPointerWords(const CallBase &CB, const DataLayout &DL,
                          SmallVectorImpl<int64_t> &Offsets) {
  if (gocArchArm64(*CB.getModule()))
    return outgoingPointerWordsA64(CB, DL, Offsets);
  unsigned GPR = 0, SSE = 0;
  uint64_t Stack = 0;
  for (unsigned I = 0; I < CB.arg_size(); ++I) {
    Type *T = CB.getArgOperand(I)->getType();
    if (T->isMetadataTy())
      continue; // an intrinsic's operand, not passed anywhere
    if (CB.paramHasAttr(I, Attribute::InAlloca) ||
        CB.paramHasAttr(I, Attribute::Preallocated))
      return false;
    if (CB.isByValArgument(I)) {
      uint64_t Size = DL.getTypeAllocSize(CB.getParamByValType(I)).getFixedValue();
      uint64_t A = std::max<uint64_t>(8, CB.getParamAlign(I).valueOrOne().value());
      Stack = alignTo(Stack, A);
      SmallVector<uint64_t, 8> Words;
      structPointerWords(CB.getParamByValType(I), DL, Stack, Words);
      Offsets.append(Words.begin(), Words.end());
      Stack = alignTo(Stack + Size, 8);
      continue;
    }
    if (T->isPointerTy() || (T->isIntegerTy() && T->getIntegerBitWidth() <= 64)) {
      if (GPR < 6) {
        ++GPR;
        continue;
      }
      // A struct of one pointer is an i64 here, though it is a ptr in a
      // register.
      SmallVector<uint64_t, 1> Words;
      if (T->isPointerTy())
        Words.push_back(0);
      else if (T->isIntegerTy(64))
        coercedPointerWords(CB, I, DL, Words);
      for (uint64_t W : Words)
        Offsets.push_back(int64_t(Stack + W));
      Stack += 8;
      continue;
    }
    if (T->isIntegerTy(128)) {
      if (GPR <= 4) {
        GPR += 2;
        continue;
      }
      Stack = alignTo(Stack, 16) + 16;
      continue;
    }
    if (T->isHalfTy() || T->isBFloatTy() || T->isFloatTy() || T->isDoubleTy() || T->isFP128Ty() ||
        (T->isVectorTy() && DL.getTypeAllocSize(T).getFixedValue() <= 16)) {
      if (SSE < 8) {
        ++SSE;
        continue;
      }
      uint64_t Size = DL.getTypeAllocSize(T).getFixedValue();
      Stack = alignTo(alignTo(Stack, Size > 8 ? 16 : 8) + Size, 8);
      continue;
    }
    if (T->isX86_FP80Ty()) {
      Stack = alignTo(Stack, 16) + 16;
      continue;
    }
    return false;
  }
  return true;
}

// goc.ptrwords for a value of type T that is a copy of the memory at Addr.
static Attribute addressWords(LLVMContext &Ctx, Type *T, Value *Addr, const DataLayout &DL) {
  auto *Arr = dyn_cast<ArrayType>(T);
  Type *E = Arr ? Arr->getElementType() : T;
  SmallVector<uint64_t, 2> Words;
  if (!(E->isIntegerTy(64) || E->isIntegerTy(128)) ||
      !memoryPointerWords(Addr, DL.getTypeAllocSize(T).getFixedValue(), DL, Words) ||
      Words.empty())
    return Attribute();
  std::string S;
  for (uint64_t W : Words)
    S += (S.empty() ? "" : ",") + std::to_string(W);
  return Attribute::get(Ctx, goc::PtrWordsAttr, S);
}

// Runs on the front end's IR, where clang loads a struct argument from memory
// of its type, or converts its one pointer, and does the reverse for a
// parameter. Later passes keep only the integer. They may also drop unused
// parameters of a static function, and an i64 that clang meant for the stack
// then arrives in a register: entryPointerRegs (SlotMD.h) reads the attribute
// too.
void markAddressWords(Module &M) {
  const DataLayout &DL = M.getDataLayout();
  LLVMContext &Ctx = M.getContext();
  Attribute Whole = Attribute::get(Ctx, goc::PtrWordsAttr, "0");
  for (Function &F : M) {
    for (Argument &A : F.args())
      for (User *U : A.users()) {
        Attribute W;
        if (isa<IntToPtrInst>(U) && A.getType()->isIntegerTy(64))
          W = Whole;
        else if (auto *S = dyn_cast<StoreInst>(U); S && S->getValueOperand() == &A)
          W = addressWords(Ctx, A.getType(), S->getPointerOperand(), DL);
        if (W.isValid())
          A.addAttr(W);
      }
    for (Instruction &I : instructions(F)) {
      auto *CB = dyn_cast<CallBase>(&I);
      if (!CB || CB->isInlineAsm() || isa<IntrinsicInst>(CB))
        continue;
      for (unsigned A = 0; A < CB->arg_size(); ++A) {
        Value *V = CB->getArgOperand(A);
        Attribute W;
        if (isa<PtrToIntInst>(V) && V->getType()->isIntegerTy(64))
          W = Whole;
        else if (auto *LI = dyn_cast<LoadInst>(V))
          W = addressWords(Ctx, LI->getType(), LI->getPointerOperand(), DL);
        if (W.isValid())
          CB->addParamAttr(A, W);
      }
    }
  }
}

} // namespace goc::sm
