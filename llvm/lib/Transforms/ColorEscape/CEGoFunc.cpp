//===- CEGoFunc.cpp - calls through Go func values ------------------------===//
//
// A gptr function pointer is a Go func value (docs/language.md §8.8): a
// pointer to Go's funcval, whose first word is the code and whose remaining
// words are the captured variables. C calls it like any function pointer:
//
//   typedef int64_t binop(int64_t, int64_t);
//   int64_t fold(gofunc(binop) f, int64_t n) { ... acc = f(acc, i); ... }
//
// The Go code expects the funcval in the closure context register and its
// arguments in Go ABIInternal registers, so each such indirect call becomes
// a direct call of a stub, one per signature in the translation unit:
//
//   goc_gofunc_<signature hash>_<TU hash>(f, args...)
//
// declared __go_extern("goc.funcval") with the layout descriptor read off
// the IR signature. lower (internal/lower/go_extern.go) emits the stub as
// for any __go_extern, except that the first C argument goes to the context
// register (DX on amd64, R26 on arm64) and the call is indirect through it.
// Sema already limited a gptr function pointer to scalars and pointers,
// whose IR types are their C types; a struct coerced to integers or passed
// in memory is refused here too.
//
//===----------------------------------------------------------------------===//

#include "Goc/Internal/ColorEscape.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/xxhash.h"

using namespace llvm;

namespace goc::ce {

// irDesc spells a scalar IR type as a __go_extern descriptor entry.
static bool irDesc(Type *T, std::string &Out) {
  if (T->isVoidTy()) {
    Out = "v";
    return true;
  }
  if (T->isPointerTy()) {
    Out = "p";
    return true;
  }
  if (auto *IT = dyn_cast<IntegerType>(T)) {
    unsigned B = IT->getBitWidth();
    if (B != 1 && B != 8 && B != 16 && B != 32 && B != 64)
      return false;
    Out = "i" + std::to_string(B);
    return true;
  }
  if (T->isFloatTy()) {
    Out = "f32";
    return true;
  }
  if (T->isDoubleTy()) {
    Out = "f64";
    return true;
  }
  return false;
}

// extAttrs keeps the attributes a stub declaration needs from a call's
// attribute set: the C extension of a small integer.
static AttributeSet extAttrs(LLVMContext &C, AttributeSet AS) {
  AttrBuilder B(C);
  for (Attribute::AttrKind K : {Attribute::ZExt, Attribute::SExt, Attribute::NoUndef})
    if (AS.hasAttribute(K))
      B.addAttribute(K);
  return AttributeSet::get(C, B);
}

namespace {

// GoFuncs decides which callees are Go func values. The color analysis
// calls any pointer read out of Go memory gptr, and a C function pointer
// may sit in Go memory, so it is not enough: a callee is a Go func value
// only when it comes from storage declared gofunc / gptr (a variable,
// parameter, field or global), from a function declared to return one, or
// from an uncolored local every store of which is one of those.
struct GoFuncs {
  ColorEscapeState &S;
  DenseMap<Value *, SmallVector<StoreInst *, 4>> Stores; // uncolored locals
  DenseMap<Value *, int> Memo;                         // 1 yes, 0 no, -1 mixed
  DenseSet<Value *> Busy;

  GoFuncs(Module &M, ColorEscapeState &S) : S(S) {
    for (Function &F : M)
      for (Instruction &I : instructions(F))
        if (auto *SI = dyn_cast<StoreInst>(&I))
          if (SI->getValueOperand()->getType()->isPointerTy())
            Stores[SI->getPointerOperand()->stripPointerCasts()].push_back(SI);
  }

  // slot: 1 declared gptr, 0 declared otherwise, -1 not declared.
  int declaredSlot(Value *Addr) {
    if (auto *II = dyn_cast<IntrinsicInst>(Addr))
      if (II->getIntrinsicID() == Intrinsic::ptr_annotation) {
        Color C = parseColorToken(annotationString(II->getArgOperand(1)));
        if (C != Color::None)
          return C == Color::GPtr;
        Addr = II->getArgOperand(0);
      }
    Addr = Addr->stripPointerCasts();
    auto It = S.SlotColor.find(Addr);
    if (It == S.SlotColor.end() || S.DefaultColoredSlots.count(Addr) ||
        S.AdoptedGptrSlots.count(Addr))
      return -1;
    return It->second == Color::GPtr;
  }

  // 1: a Go func value; 0: not; -1: sometimes (an error).
  int of(Value *V) {
    V = V->stripPointerCasts();
    if (isa<ConstantPointerNull>(V) || isa<UndefValue>(V) || isa<PoisonValue>(V))
      return 2; // neutral
    auto It = Memo.find(V);
    if (It != Memo.end())
      return It->second;
    if (!Busy.insert(V).second)
      return 2; // a cycle through phis: decided by the other inputs
    int R = 0;
    SmallVector<Value *, 4> In;
    if (auto *LI = dyn_cast<LoadInst>(V)) {
      Value *Addr = LI->getPointerOperand();
      int D = declaredSlot(Addr);
      if (D >= 0) {
        R = D;
      } else if (isa<AllocaInst>(Addr->stripPointerCasts())) {
        for (StoreInst *SI : Stores.lookup(Addr->stripPointerCasts()))
          In.push_back(SI->getValueOperand());
      }
    } else if (auto *CB = dyn_cast<CallBase>(V)) {
      if (Function *F = CB->getCalledFunction()) {
        auto SC = S.SlotColor.find(F);
        R = SC != S.SlotColor.end() && SC->second == Color::GPtr;
      }
    } else if (auto *PN = dyn_cast<PHINode>(V)) {
      In.append(PN->incoming_values().begin(), PN->incoming_values().end());
    } else if (auto *SelI = dyn_cast<SelectInst>(V)) {
      In = {SelI->getTrueValue(), SelI->getFalseValue()};
    }
    if (!In.empty()) {
      bool Yes = false, No = false;
      for (Value *X : In) {
        int A = of(X);
        Yes |= A == 1 || A == -1;
        No |= A == 0 || A == -1;
      }
      R = Yes && No ? -1 : Yes ? 1 : 0;
    }
    Busy.erase(V);
    Memo[V] = R;
    return R;
  }

  // checkArgs: a C function of this TU that gets a Go func value must keep
  // it in a gofunc parameter, or its calls through it would run the
  // funcval as C code. (A C function defined elsewhere is not checked.)
  void checkArgs(CallInst *CI, Function *Callee) {
    if (Callee->isDeclaration())
      return;
    for (unsigned I = 0, E = CI->arg_size(); I != E && I < Callee->arg_size(); ++I) {
      if (of(CI->getArgOperand(I)) != 1)
        continue;
      Argument *A = Callee->getArg(I);
      bool Ok = false;
      for (User *U : A->users())
        if (auto *SI = dyn_cast<StoreInst>(U))
          if (SI->getValueOperand() == A && declaredSlot(SI->getPointerOperand()) == 1)
            Ok = true;
      if (!Ok)
        S.error(CI, "passes a Go func value as parameter " + Twine(I + 1) +
                        " of " + Callee->getName() +
                        ", which is not declared gofunc(F)");
    }
  }
};

} // namespace

unsigned lowerGoFuncCalls(Module &M, ColorEscapeState &S) {
  SmallVector<CallInst *, 16> Work;
  GoFuncs G(M, S);
  for (Function &F : M) {
    if (F.isDeclaration())
      continue;
    for (Instruction &I : instructions(F)) {
      auto *CI = dyn_cast<CallInst>(&I);
      if (!CI || CI->isInlineAsm())
        continue;
      if (Function *Callee = CI->getCalledFunction()) {
        G.checkArgs(CI, Callee);
        continue;
      }
      int R = G.of(CI->getCalledOperand());
      if (R == 1)
        Work.push_back(CI);
      else if (R == -1)
        S.error(CI, "this function pointer holds a Go func value on some "
                    "paths and a C function on others; declare it "
                    "gofunc(F) and keep C functions out of it");
    }
  }
  if (Work.empty())
    return 0;

  LLVMContext &C = M.getContext();
  Type *Ptr = PointerType::getUnqual(C);
  uint64_t TU = xxh3_64bits(M.getSourceFileName());
  unsigned N = 0;
  for (CallInst *CI : Work) {
    FunctionType *FT = CI->getFunctionType();
    AttributeList AL = CI->getAttributes();
    std::string Desc, D;
    bool OK = !FT->isVarArg() && irDesc(FT->getReturnType(), D);
    Desc = "|" + D + "|p";
    for (unsigned I = 0, E = FT->getNumParams(); OK && I != E; ++I) {
      AttributeSet AS = AL.getParamAttrs(I);
      OK = irDesc(FT->getParamType(I), D) && !AS.hasAttribute(Attribute::ByVal) &&
           !AS.hasAttribute(Attribute::StructRet) && !AS.hasAttribute(Attribute::InReg) &&
           !AS.hasAttribute(Attribute::InAlloca) && !AS.hasAttribute(Attribute::Preallocated);
      Desc += "|" + D;
    }
    if (!OK) {
      S.error(CI, "a call through a Go func value (gptr function pointer) "
                  "passes only scalars and pointers, not variadic arguments "
                  "or structs by value");
      continue;
    }

    // The stub's attributes: the extensions of the result and arguments.
    SmallVector<AttributeSet, 8> PA{AttributeSet()};
    std::string Key = Desc + "/" + extAttrs(C, AL.getRetAttrs()).getAsString();
    for (unsigned I = 0, E = FT->getNumParams(); I != E; ++I) {
      PA.push_back(extAttrs(C, AL.getParamAttrs(I)));
      Key += "/" + PA.back().getAsString();
    }
    AttributeList StubAL = AttributeList::get(C, AttributeSet(),
                                              extAttrs(C, AL.getRetAttrs()), PA);
    std::string Name = "goc_gofunc_" + utohexstr(xxh3_64bits(Key), true) + "_" +
                       utohexstr(TU, true);
    Function *Stub = M.getFunction(Name);
    if (!Stub) {
      SmallVector<Type *, 8> Params{Ptr};
      Params.append(FT->param_begin(), FT->param_end());
      Stub = Function::Create(FunctionType::get(FT->getReturnType(), Params, false),
                              GlobalValue::ExternalLinkage, Name, M);
      Stub->setDSOLocal(true);
      Stub->setAttributes(StubAL);
      annotateFunction(M, Stub, "goc.attr.go_extern:goc.funcval" + Desc,
                       "goc.gofunc.ann");
    }

    SmallVector<Value *, 8> Args{CI->getCalledOperand()};
    Args.append(CI->arg_begin(), CI->arg_end());
    IRBuilder<> B(CI);
    CallInst *New = B.CreateCall(Stub, Args);
    New->setAttributes(StubAL);
    New->copyMetadata(*CI);
    New->takeName(CI);
    auto It = S.Info.find(CI);
    if (It != S.Info.end()) {
      PtrInfo PI = It->second;
      S.Info.erase(It);
      S.Info[New] = PI;
    }
    CI->replaceAllUsesWith(New);
    CI->eraseFromParent();
    ++N;
  }
  return N;
}

} // namespace goc::ce
