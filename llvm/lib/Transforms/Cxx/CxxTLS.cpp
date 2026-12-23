//===- CxxTLS.cpp - thread_local and __thread: one instance per goroutine -===//
//
// A goroutine changes threads, so the thread's TLS block is no use, and Go
// has no per-goroutine storage a C object could name. Each thread_local
// variable X becomes a control record with X's linkage,
//
//   __goc_tlsv_X = { size, alignment, initial image or null, index }
//
// and its address in a function the result of __goc_tls_get(&__goc_tlsv_X),
// which finds the calling goroutine's block by its g and makes X's storage
// (off the goroutine stack, so the address never changes) on first use:
// cmd/goc/cxxrt/goc_cxxrt.cc. index is 0 until some goroutine uses X.
//
// The address is the same for the whole life of a goroutine, and a function
// never runs on two of them, so the call is memory(none): LLVM may use one
// call for several accesses.
//
// A C++ file that only declares X reaches it through a wrapper that calls
// X's dynamic initialisation, _ZTHX, if the linker finds one. Go's linker
// has no weak references, so the file that defines X always defines _ZTHX,
// empty if need be, and the test goes away.
//
//===----------------------------------------------------------------------===//

#include "CxxInternal.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/ReplaceConstant.h"
#include "llvm/Transforms/Utils/ModuleUtils.h"

using namespace llvm;

namespace goc::cxx {

static Function *tlsGet(Module &M) {
  auto *Ptr = PointerType::getUnqual(M.getContext());
  FunctionCallee C = M.getOrInsertFunction("__goc_tls_get", FunctionType::get(Ptr, {Ptr}, false));
  auto *F = cast<Function>(C.getCallee());
  F->setDSOLocal(true);
  F->setDoesNotThrow();
  if (F->isDeclaration()) {
    F->addFnAttr(Attribute::WillReturn);
    F->setMemoryEffects(MemoryEffects::none());
    F->addRetAttr(Attribute::NonNull);
  }
  return F;
}

static GlobalVariable *control(GlobalVariable &X) {
  Module &M = *X.getParent();
  LLVMContext &C = M.getContext();
  const DataLayout &DL = M.getDataLayout();
  auto *I64 = Type::getInt64Ty(C);
  auto *Ptr = PointerType::getUnqual(C);
  auto *Ty = StructType::get(C, {I64, I64, Ptr, I64});
  std::string Name = "__goc_tlsv_" + identifier(X.getName());
  Constant *Init = nullptr;
  if (!X.isDeclaration()) {
    Constant *Image = ConstantPointerNull::get(Ptr);
    if (!X.getInitializer()->isNullValue() && !isa<UndefValue>(X.getInitializer())) {
      auto *T = new GlobalVariable(M, X.getValueType(), true, GlobalValue::PrivateLinkage,
                                   X.getInitializer(), Name + ".init");
      T->setAlignment(X.getAlign());
      Image = T;
    }
    uint64_t Alignment = std::max<uint64_t>(
        X.getAlign().valueOrOne().value(), DL.getABITypeAlign(X.getValueType()).value());
    Init = ConstantStruct::get(
        Ty, {ConstantInt::get(I64, DL.getTypeAllocSize(X.getValueType()).getFixedValue()),
             ConstantInt::get(I64, Alignment), Image, ConstantInt::get(I64, 0)});
  }
  auto *G = new GlobalVariable(M, Ty, false, X.getLinkage(), Init, Name);
  G->setDSOLocal(true);
  G->setAlignment(Align(8));
  // extern __thread int x __attribute__((weak)): nothing to test for.
  if (G->hasExternalWeakLinkage())
    G->setLinkage(GlobalValue::ExternalLinkage);
  return G;
}

// _ZTH<X>, the Itanium name of X's thread-local initialisation function.
static std::string initName(StringRef X) {
  if (X.consume_front("_Z"))
    return ("_ZTH" + X).str();
  return "_ZTH" + std::to_string(X.size()) + X.str();
}

static void defineInitFunctions(Module &M) {
  SmallVector<GlobalVariable *, 8> Vars;
  for (GlobalVariable &X : M.globals())
    if (X.isThreadLocal() && !X.isDeclaration() && !X.hasLocalLinkage())
      Vars.push_back(&X);
  auto *FT = FunctionType::get(Type::getVoidTy(M.getContext()), false);
  for (GlobalVariable *X : Vars) {
    std::string Name = initName(X->getName());
    GlobalValue *Old = M.getNamedValue(Name);
    if (Old && !Old->isDeclaration())
      continue;
    auto *F = Function::Create(FT, X->getLinkage(), "", M);
    F->setDSOLocal(true);
    F->setDoesNotThrow();
    IRBuilder<>(BasicBlock::Create(M.getContext(), "", F)).CreateRetVoid();
    if (Old) {
      Old->replaceAllUsesWith(F);
      Old->eraseFromParent();
    }
    F->setName(Name);
  }
  for (Function &F : M)
    if (F.hasExternalWeakLinkage() && F.getName().starts_with("_ZTH")) {
      F.setLinkage(GlobalValue::ExternalLinkage);
      F.setDSOLocal(true);
    }
}

void lowerThreadLocals(Module &M) {
  defineInitFunctions(M);
  SmallVector<GlobalVariable *, 8> Vars;
  SmallVector<Constant *, 8> Constants;
  for (GlobalVariable &X : M.globals())
    if (X.isThreadLocal()) {
      Vars.push_back(&X);
      Constants.push_back(&X);
    }
  if (Vars.empty())
    return;
  SmallPtrSet<Constant *, 8> Set(Constants.begin(), Constants.end());
  removeFromUsedLists(M, [&](Constant *C) { return Set.count(C->stripPointerCasts()) != 0; });
  convertUsersOfConstantsToInstructions(Constants);
  Function *Get = tlsGet(M);
  for (GlobalVariable *X : Vars) {
    GlobalVariable *Ctl = nullptr;
    auto address = [&](Instruction *At) {
      if (!Ctl)
        Ctl = control(*X);
      IRBuilder<> B(At);
      CallInst *CI = B.CreateCall(Get, {Ctl});
      CI->addRetAttr(Attribute::getWithAlignment(M.getContext(), X->getAlign().valueOrOne()));
      return CI;
    };
    if (!X->isDeclaration())
      Ctl = control(*X); // other files may refer to it
    // Every round removes at least the first use, a phi's perhaps several.
    while (!X->use_empty()) {
      Use &U = *X->use_begin();
      auto *I = dyn_cast<Instruction>(U.getUser());
      if (!I)
        report_fatal_error("goc-cxx: the address of thread_local " + X->getName() +
                           " in a constant");
      if (auto *II = dyn_cast<IntrinsicInst>(I);
          II && II->getIntrinsicID() == Intrinsic::threadlocal_address) {
        II->replaceAllUsesWith(address(II));
        II->eraseFromParent();
      } else if (auto *Phi = dyn_cast<PHINode>(I)) {
        // Every edge from one block must carry the same value.
        BasicBlock *From = Phi->getIncomingBlock(U);
        Value *A = address(From->getTerminator());
        for (unsigned N = 0; N < Phi->getNumIncomingValues(); ++N)
          if (Phi->getIncomingBlock(N) == From && Phi->getIncomingValue(N) == X)
            Phi->setIncomingValue(N, A);
      } else {
        U.set(address(I));
      }
    }
    X->eraseFromParent();
  }
}

} // namespace goc::cxx
