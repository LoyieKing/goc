//===- CEStoreCheck.cpp - --check-stack-stores ----------------------===//
//
// A debugging aid (docs/language.md §8.5). C may be handed an address of the
// goroutine stack (a Go caller's &x) in a plain T *. It is good for the call:
// while it stays in registers and C's own frame, every stack copy rebases it.
// Stored anywhere else it goes stale at the next copy. For an sptr that is a
// compile error; for a T * the compiler cannot tell where it came from.
//
// With the switch every pointer stored through an address that is not one of
// the function's own stack locals is tested at run time: it is FATAL if the
// value lies in this goroutine's stack and the destination does not. (A
// destination on the stack is fine: the caller's struct is in the caller's
// frame map.) The pointer fields of a struct copy are tested too, when the
// type can be told. Union members, and integers a pointer was cast to (but for
// atomic exchanges, which clang does on integers), are not.

#include "Goc/Internal/ColorEscape.h"
#include "Goc/Internal/StackMap.h"

namespace goc::ce {

static cl::opt<bool> CheckStackStores(
    "goc-check-stack-stores", cl::init(false),
    cl::desc("test at run time that no goroutine stack address is stored "
             "outside the stack (goc build --check-stack-stores)"));

namespace {

// Memory that is no part of the frame this function's maps describe.
bool mayOutliveMaps(Value *Dest) { return !isa<AllocaInst>(getUnderlyingObject(Dest, 0)); }

bool mayBeStackAddress(Value *V) {
  Value *B = getUnderlyingObject(V, 0);
  if (isa<Constant>(B))
    return false; // NULL, globals, functions, casts of integers
  if (auto *CI = dyn_cast<CallInst>(B))
    if (Function *F = CI->getCalledFunction())
      if (F->getName() == "goc_shadowalloc" || F->getName() == "goc.shadow.local" ||
          F->getName() == "goc_dynalloc")
        return false;
  return true;
}

// The struct a memcpy of Len bytes from / to Addr copies, if the IR says.
Type *copiedType(Value *Addr, uint64_t Len, const DataLayout &DL) {
  Type *T = nullptr;
  Addr = Addr->stripPointerCasts();
  if (auto *AI = dyn_cast<AllocaInst>(Addr))
    T = AI->getAllocatedType();
  else if (auto *GEP = dyn_cast<GEPOperator>(Addr))
    T = GEP->getResultElementType();
  else if (auto *A = dyn_cast<Argument>(Addr))
    T = A->hasByValAttr() ? A->getParamByValType()
        : A->hasStructRetAttr() ? A->getParamStructRetType() : nullptr;
  else if (auto *GV = dyn_cast<GlobalVariable>(Addr))
    T = GV->getValueType();
  if (!T || !T->isSized() || DL.getTypeAllocSize(T).isScalable() ||
      DL.getTypeAllocSize(T).getFixedValue() != Len)
    return nullptr;
  return T;
}

struct Checker {
  Module &M;
  const DataLayout &DL;
  FunctionCallee Check;
  unsigned Sites = 0;

  explicit Checker(Module &M) : M(M), DL(M.getDataLayout()) {
    LLVMContext &C = M.getContext();
    Type *Ptr = PointerType::getUnqual(C);
    Check = M.getOrInsertFunction(
        "goc_check_stored",
        FunctionType::get(Type::getVoidTy(C), {Ptr, Ptr, Ptr, Type::getInt64Ty(C)}, false));
  }

  Value *text(IRBuilder<> &B, Instruction &I, size_t &Len) {
    std::string Where = "in " + I.getFunction()->getName().str();
    if (const DebugLoc &L = I.getDebugLoc())
      Where = (cast<DIScope>(L.getScope())->getFilename() + ":" + Twine(L.getLine()) + ":" +
               Twine(L.getCol()))
                  .str();
    std::string Msg = "goc FATAL stack store: " + Where +
                      ": the address of a Go stack variable is stored in memory that "
                      "does not move with the stack\n";
    Len = Msg.size();
    return B.CreateGlobalString(Msg, "goc.stackstore.msg");
  }

  void run(Function &F) {
    SmallVector<Instruction *, 32> Work;
    for (Instruction &I : instructions(F))
      if (isa<StoreInst>(I) || isa<MemCpyInst>(I) || isa<MemMoveInst>(I) ||
          isa<AtomicRMWInst>(I) || isa<AtomicCmpXchgInst>(I))
        Work.push_back(&I);
    for (Instruction *I : Work) {
      IRBuilder<> B(I);
      SmallVector<Value *, 4> Vals;
      Value *Dest = nullptr;
      if (auto *MT = dyn_cast<MemTransferInst>(I)) {
        Dest = MT->getRawDest();
        auto *Len = dyn_cast<ConstantInt>(MT->getLength());
        if (!Len || !mayOutliveMaps(Dest))
          continue;
        Value *Src = MT->getRawSource();
        Type *T = copiedType(Src, Len->getZExtValue(), DL);
        if (!T)
          T = copiedType(Dest, Len->getZExtValue(), DL);
        SmallVector<uint64_t, 8> Words;
        if (T)
          goc::sm::structPointerWords(T, DL, 0, Words);
        for (uint64_t W : Words)
          Vals.push_back(B.CreateAlignedLoad(
              B.getPtrTy(), B.CreateConstInBoundsGEP1_64(B.getInt8Ty(), Src, W), Align(1)));
      } else {
        Value *V;
        if (auto *SI = dyn_cast<StoreInst>(I)) {
          Dest = SI->getPointerOperand();
          V = SI->getValueOperand();
        } else if (auto *RMW = dyn_cast<AtomicRMWInst>(I)) {
          Dest = RMW->getPointerOperand();
          V = RMW->getValOperand();
        } else {
          Dest = cast<AtomicCmpXchgInst>(I)->getPointerOperand();
          V = cast<AtomicCmpXchgInst>(I)->getNewValOperand();
        }
        // clang exchanges pointers as integers, read from a temporary.
        if (!isa<StoreInst>(I) && V->getType()->isIntegerTy(64) && !isa<Constant>(V) &&
            (isa<AtomicCmpXchgInst>(I) ||
             cast<AtomicRMWInst>(I)->getOperation() == AtomicRMWInst::Xchg))
          V = B.CreateIntToPtr(V, B.getPtrTy());
        if (!V->getType()->isPointerTy() || !mayOutliveMaps(Dest) || !mayBeStackAddress(V))
          continue;
        Vals.push_back(V);
      }
      if (Vals.empty())
        continue;
      ++Sites;
      size_t Len;
      Value *Msg = text(B, *I, Len);
      for (Value *V : Vals)
        B.CreateCall(Check, {V, Dest, Msg, B.getInt64(Len)});
    }
  }
};

} // namespace

unsigned insertStoreChecks(Module &M) {
  if (!CheckStackStores)
    return 0;
  Checker C(M);
  for (Function &F : M)
    if (!F.isDeclaration())
      C.run(F);
  return C.Sites;
}

} // namespace goc::ce
