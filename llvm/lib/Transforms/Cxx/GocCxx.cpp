//===- GocCxx.cpp - the goc-cxx pass: what a Go object has no word for --===//
//
// Runs first on clang's IR, C and C++ alike, before any pointer analysis
// (docs/design/cxx.md). It removes the constructs that only an ELF linker,
// the C start-up code or the C thread library give a meaning:
//
//   comdat, section     dropped. Weak linkage stays, and says all goc needs:
//                       the converter turns it into a program-wide DUPOK
//                       symbol.
//   function aliases    become functions that call their aliasee; a Go object
//                       has no second name for an address. clang makes a
//                       complete-object constructor an alias of the equal
//                       base-object one.
//   llvm.global_ctors   becomes one function per priority,
//                       __goc_ctor_<priority>_<tu>, which goc's toolexec hook
//                       calls from the package's variable initialisation.
//   llvm.global_dtors   dropped: a Go program ends without running them.
//   thread_local        becomes a control record and calls of __goc_tls_get
//                       (CxxTLS.cpp).
//   musttail            becomes an ordinary call. Go's tables cannot say that
//                       a frame is gone before the function ends, and the
//                       repair of frame addresses writes to it.
//   preserve_most,      the C convention. After such a call hardly a register
//   preserve_all,       is free for the repair of frame addresses, and it
//   preserve_none       would have to look into all of them.
//   variadic long       16-byte arguments take 8-byte slots (CxxVarArgs.cpp):
//   double              a goroutine's stack pointer is a multiple of 8 only.
//   exceptions, other   an error that says so.
//   conventions
//
//===----------------------------------------------------------------------===//

#include "CxxInternal.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/IR/CallingConv.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Module.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/raw_ostream.h"

#include <map>
#include <vector>

using namespace llvm;

static cl::opt<std::string>
    TUTag("goc-tu", cl::desc("goc-cxx: tag of this file in the names of its "
                             "constructor functions (default: from the file name)"),
          cl::init(""));

namespace goc::cxx {

std::string identifier(StringRef Name) {
  std::string S;
  for (char C : Name)
    S += llvm::isAlnum(C) || C == '_' ? C : '_';
  return S;
}

namespace {

unsigned rejectExceptions(Module &M) {
  unsigned Errors = 0;
  auto complain = [&](Function &F) {
    errs() << M.getSourceFileName() << ": error: " << F.getName()
           << " uses C++ exceptions, which goc does not support (goc compiles "
              "C++ with -fno-exceptions)\n";
    ++Errors;
  };
  for (Function &F : M) {
    if (F.isDeclaration()) {
      StringRef N = F.getName();
      if (!F.use_empty() && (N == "__cxa_throw" || N == "__cxa_rethrow" ||
                             N == "__cxa_begin_catch"))
        for (User *U : F.users())
          if (auto *I = dyn_cast<Instruction>(U)) {
            complain(*I->getFunction());
            break;
          }
      continue;
    }
    for (Instruction &I : instructions(F))
      if (isa<InvokeInst>(I) || isa<LandingPadInst>(I) || isa<ResumeInst>(I)) {
        complain(F);
        break;
      }
  }
  return Errors;
}

void dropLinkerPlacement(Module &M) {
  for (Function &F : M) {
    F.setComdat(nullptr);
    F.setSection("");
    F.setPartition("");
    // An assembler-local name, as clang gives a coroutine's helpers, has no
    // ELF symbol for the converter to find.
    if (F.hasPrivateLinkage())
      F.setLinkage(GlobalValue::InternalLinkage);
    // Only unwinding reads it, and goc emits no unwind tables.
    if (F.hasPersonalityFn())
      F.setPersonalityFn(nullptr);
  }
  for (GlobalVariable &G : M.globals()) {
    G.setComdat(nullptr);
    G.setPartition("");
    // llvm.metadata marks the strings of the annotations, which are not data.
    if (G.hasSection() && G.getSection() != "llvm.metadata")
      G.setSection("");
  }
  auto &Comdats = M.getComdatSymbolTable();
  Comdats.clear();
}

void plainTailCalls(Module &M) {
  for (Function &F : M)
    for (Instruction &I : instructions(F))
      if (auto *CI = dyn_cast<CallInst>(&I); CI && CI->isMustTailCall())
        CI->setTailCallKind(CallInst::TCK_None);
}

// Returns the number of functions with a convention goc does not know.
unsigned plainCallingConvs(Module &M) {
  unsigned Errors = 0;
  auto plain = [&](CallingConv::ID CC, Function &F) {
    switch (CC) {
    case CallingConv::C:
    case CallingConv::Fast: // a coroutine's parts
    case CallingConv::Cold:
      return CC;
    case CallingConv::PreserveMost:
    case CallingConv::PreserveAll:
    case CallingConv::PreserveNone:
      break;
    default:
      errs() << M.getSourceFileName() << ": error: " << F.getName()
             << " has or calls a function of calling convention " << CC
             << ", which goc does not support\n";
      ++Errors;
    }
    return CallingConv::ID(CallingConv::C);
  };
  for (Function &F : M) {
    F.setCallingConv(plain(F.getCallingConv(), F));
    for (Instruction &I : instructions(F))
      if (auto *CB = dyn_cast<CallBase>(&I))
        CB->setCallingConv(plain(CB->getCallingConv(), F));
  }
  return Errors;
}

void aliasesToFunctions(Module &M) {
  SmallVector<GlobalAlias *, 8> Aliases;
  for (GlobalAlias &A : M.aliases())
    Aliases.push_back(&A);
  for (GlobalAlias *A : Aliases) {
    auto *Target = dyn_cast<Function>(A->getAliasee()->stripPointerCastsAndAliases());
    if (!Target || Target->isVarArg())
      continue;
    auto *F = Function::Create(Target->getFunctionType(), A->getLinkage(), "", M);
    F->copyAttributesFrom(Target);
    F->setLinkage(A->getLinkage());
    F->setVisibility(A->getVisibility());
    F->setDSOLocal(A->isDSOLocal());
    F->setComdat(nullptr);
    F->takeName(A);
    A->replaceAllUsesWith(F);
    A->eraseFromParent();
    IRBuilder<> B(BasicBlock::Create(M.getContext(), "", F));
    SmallVector<Value *, 8> Args;
    for (Argument &Arg : F->args())
      Args.push_back(&Arg);
    CallInst *CI = B.CreateCall(Target, Args);
    CI->setCallingConv(Target->getCallingConv());
    // The parameter and result attributes (sret, byval, signext) are part of
    // the calling convention.
    AttributeList FA = Target->getAttributes();
    SmallVector<AttributeSet, 8> Params;
    for (unsigned I = 0; I < Args.size(); ++I)
      Params.push_back(FA.getParamAttrs(I));
    CI->setAttributes(AttributeList::get(M.getContext(), AttributeSet(),
                                         FA.getRetAttrs(), Params));
    if (F->getReturnType()->isVoidTy())
      B.CreateRetVoid();
    else
      B.CreateRet(CI);
  }
}

void lowerGlobalCtors(Module &M) {
  if (GlobalVariable *D = M.getNamedGlobal("llvm.global_dtors"))
    D->eraseFromParent();
  GlobalVariable *GV = M.getNamedGlobal("llvm.global_ctors");
  if (!GV)
    return;
  std::map<uint64_t, std::vector<Constant *>> ByPriority;
  if (auto *List = GV->hasInitializer() ? dyn_cast<ConstantArray>(GV->getInitializer())
                                        : nullptr)
    for (Use &U : List->operands()) {
      auto *E = cast<ConstantStruct>(U);
      if (!E->getOperand(1)->isNullValue())
        ByPriority[cast<ConstantInt>(E->getOperand(0))->getZExtValue()].push_back(
            E->getOperand(1));
    }
  GV->eraseFromParent();
  std::string Tag = TUTag.empty()
                        ? identifier(sys::path::filename(M.getSourceFileName()))
                        : identifier(TUTag);
  for (auto &[Priority, Ctors] : ByPriority) {
    std::string Digits = std::to_string(Priority);
    Digits.insert(0, Digits.size() < 5 ? 5 - Digits.size() : 0, '0');
    auto *F = Function::Create(
        FunctionType::get(Type::getVoidTy(M.getContext()), false),
        GlobalValue::ExternalLinkage, "__goc_ctor_" + Digits + "_" + Tag, M);
    F->setDSOLocal(true);
    F->addFnAttr(Attribute::NoUnwind);
    if (!Ctors.empty())
      if (auto *C = dyn_cast<Function>(Ctors.front()->stripPointerCasts()))
        for (StringRef Kind : {"frame-pointer", "target-cpu", "target-features"})
          if (C->hasFnAttribute(Kind))
            F->addFnAttr(C->getFnAttribute(Kind));
    IRBuilder<> B(BasicBlock::Create(M.getContext(), "", F));
    // Constructors may be declared with parameters (argc, argv, envp in
    // glibc); a call without them passes nothing, which a Go program has not.
    auto *FT = FunctionType::get(B.getVoidTy(), false);
    for (Constant *C : Ctors)
      B.CreateCall(FT, C);
    B.CreateRetVoid();
  }
}

} // namespace
} // namespace goc::cxx

int goc::runCxxLowering(Module &M) {
  if (unsigned Errors = cxx::rejectExceptions(M))
    return Errors;
  if (unsigned Errors = cxx::plainCallingConvs(M))
    return Errors;
  cxx::dropLinkerPlacement(M);
  cxx::plainTailCalls(M);
  cxx::lowerVarArgs(M);
  cxx::lowerThreadLocals(M);
  cxx::aliasesToFunctions(M);
  cxx::lowerGlobalCtors(M);
  return 0;
}
