//===- SMLibcalls.cpp - calls that the backend would make --------------===//
//
// The backend turns some operations into calls of library functions: a
// division of i128 (__divti3), long double on arm64 (__addtf3), fmod, floor
// without SSE4.1. The stack may move in such a call as in any other, but the
// IR does not show it: no pointer that lives across it gets a root, no stack
// map is written for it, and since most of these nodes have no chain, the
// scheduler may even place the call between the STACKMAP of another call and
// that call. So goc-stackmap first writes these calls out, after O3 has made
// the best of the operations.
//
// What is a call depends on the target and its features; the tables follow
// what llc of LLVM 19 does for x86-64 and arm64. goc-llc reports a call that
// is still made behind the back of this pass (GocObjTables.cpp).

#include "Goc/Internal/StackMap.h"

#include "llvm/ADT/StringSwitch.h"
#include "llvm/TargetParser/Triple.h"

using namespace llvm;

namespace goc::sm {
namespace {

// Elementary functions: the backend has no instruction for them.
bool isElementary(Intrinsic::ID ID) {
  switch (ID) {
  case Intrinsic::sin: case Intrinsic::cos: case Intrinsic::tan:
  case Intrinsic::exp: case Intrinsic::exp2: case Intrinsic::exp10:
  case Intrinsic::log: case Intrinsic::log2: case Intrinsic::log10:
  case Intrinsic::pow: case Intrinsic::powi: case Intrinsic::ldexp:
  case Intrinsic::frexp:
    return true;
  default:
    return false;
  }
}
bool isRounding(Intrinsic::ID ID) {
  switch (ID) {
  case Intrinsic::floor: case Intrinsic::ceil: case Intrinsic::trunc:
  case Intrinsic::rint: case Intrinsic::nearbyint: case Intrinsic::round:
  case Intrinsic::roundeven:
    return true;
  default:
    return false;
  }
}

StringRef mathName(Intrinsic::ID ID) {
  switch (ID) {
  case Intrinsic::sin: return "sin";
  case Intrinsic::cos: return "cos";
  case Intrinsic::tan: return "tan";
  case Intrinsic::exp: return "exp";
  case Intrinsic::exp2: return "exp2";
  case Intrinsic::exp10: return "exp10";
  case Intrinsic::log: return "log";
  case Intrinsic::log2: return "log2";
  case Intrinsic::log10: return "log10";
  case Intrinsic::pow: return "pow";
  case Intrinsic::ldexp: return "ldexp";
  case Intrinsic::frexp: return "frexp";
  case Intrinsic::floor: return "floor";
  case Intrinsic::ceil: return "ceil";
  case Intrinsic::trunc: return "trunc";
  case Intrinsic::rint: return "rint";
  case Intrinsic::nearbyint: return "nearbyint";
  case Intrinsic::round: return "round";
  case Intrinsic::roundeven: return "roundeven";
  case Intrinsic::sqrt: return "sqrt";
  case Intrinsic::fma: return "fma";
  case Intrinsic::minnum: return "fmin";
  case Intrinsic::maxnum: return "fmax";
  case Intrinsic::lround: return "lround";
  case Intrinsic::llround: return "llround";
  case Intrinsic::lrint: return "lrint";
  case Intrinsic::llrint: return "llrint";
  default: return "";
  }
}
Intrinsic::ID mathIntrinsic(StringRef Name) {
  return StringSwitch<Intrinsic::ID>(Name)
      .Case("sin", Intrinsic::sin).Case("cos", Intrinsic::cos).Case("tan", Intrinsic::tan)
      .Case("exp", Intrinsic::exp).Case("exp2", Intrinsic::exp2).Case("exp10", Intrinsic::exp10)
      .Case("log", Intrinsic::log).Case("log2", Intrinsic::log2).Case("log10", Intrinsic::log10)
      .Case("pow", Intrinsic::pow).Case("ldexp", Intrinsic::ldexp)
      .Case("floor", Intrinsic::floor).Case("ceil", Intrinsic::ceil).Case("trunc", Intrinsic::trunc)
      .Case("rint", Intrinsic::rint).Case("nearbyint", Intrinsic::nearbyint)
      .Case("round", Intrinsic::round).Case("roundeven", Intrinsic::roundeven)
      .Case("sqrt", Intrinsic::sqrt).Case("fmin", Intrinsic::minnum).Case("fmax", Intrinsic::maxnum)
      .Default(Intrinsic::not_intrinsic);
}

class Rewriter {
  Function &F;
  Module &M;
  LLVMContext &C;
  bool Arm64, Optimize;
  bool Half, HalfConv, Round, Fma; // the target has instructions for these
  SmallVector<Instruction *, 16> Work;

  Type *Int(unsigned Bits) { return IntegerType::get(C, Bits); }
  static bool small(Type *T) { return T->isHalfTy() || T->isBFloatTy(); }
  // Not i256 and up: LLVM expands those in the IR.
  static bool wide(Type *T) {
    return T->isIntegerTy() && T->getIntegerBitWidth() > 64 && T->getIntegerBitWidth() <= 128;
  }

  // GCC's names for the types in the names of its functions.
  static StringRef mode(Type *T) {
    if (T->isIntegerTy())
      return T->getIntegerBitWidth() <= 32 ? "si" : T->getIntegerBitWidth() <= 64 ? "di" : "ti";
    return T->isHalfTy() ? "hf" : T->isBFloatTy() ? "bf" : T->isFloatTy() ? "sf" : T->isDoubleTy() ? "df"
           : T->isX86_FP80Ty() ? "xf" : "tf";
  }
  StringRef suffix(Type *T) {
    return T->isFloatTy() ? "f" : T->isDoubleTy() ? "" : T->isFP128Ty() && !Arm64 ? "f128" : "l";
  }

  Value *call(IRBuilder<> &B, const Twine &Name, Type *Ret, ArrayRef<Value *> Args) {
    SmallVector<Type *, 3> Types;
    for (Value *A : Args)
      Types.push_back(A->getType());
    FunctionCallee Callee = M.getOrInsertFunction(Name.str(), FunctionType::get(Ret, Types, false));
    CallInst *CI = B.CreateCall(Callee, Args);
    CI->setDoesNotThrow();
    // Or the backend makes a node of floor() again.
    CI->addFnAttr(Attribute::NoBuiltin);
    return CI;
  }

  // Does the backend divide by the constant without a call
  // (TargetLowering::expandDIVREMByConstant)?
  bool dividesInline(BinaryOperator &I) {
    auto *D = dyn_cast<ConstantInt>(I.getOperand(1));
    if (!D || !Optimize || F.hasOptSize() || I.getType()->getIntegerBitWidth() != 128 ||
        (I.getOpcode() != Instruction::UDiv && I.getOpcode() != Instruction::URem))
      return false;
    APInt V = D->getValue();
    if (V.uge(APInt::getOneBitSet(128, 64)) || V.ule(1))
      return false;
    V.lshrInPlace(V.countr_zero());
    return V.ugt(1) && APInt::getOneBitSet(128, 64).urem(V) == 1;
  }

  // Is ID, of T, a call?
  bool mathCall(Intrinsic::ID ID, Type *T) {
    if (small(T))
      return false; // done as float, see promotes
    if (isElementary(ID))
      return true;
    if (isRounding(ID))
      return !(T->isFloatTy() || T->isDoubleTy()) || !(Arm64 || Round);
    switch (ID) {
    case Intrinsic::fma:
      return !(T->isFloatTy() || T->isDoubleTy()) || !(Arm64 || Fma);
    case Intrinsic::minnum: case Intrinsic::maxnum:
      return T->isX86_FP80Ty() || T->isFP128Ty();
    case Intrinsic::lround: case Intrinsic::llround:
      return !Arm64 || T->isFP128Ty();
    case Intrinsic::lrint: case Intrinsic::llrint: case Intrinsic::sqrt:
      return T->isFP128Ty();
    default:
      return false;
    }
  }

  // Is the operation on half or bfloat to be done on float, because that, or
  // converting, takes a call?
  bool promotes(Instruction &I, Type *T) {
    if (!small(T))
      return false;
    auto *II = dyn_cast<IntrinsicInst>(&I);
    Intrinsic::ID ID = II ? II->getIntrinsicID() : Intrinsic::not_intrinsic;
    if (I.getOpcode() == Instruction::FRem || mathCall(ID, Type::getFloatTy(C)))
      return true;
    if (Arm64 || (T->isHalfTy() && Half))
      return false;
    bool Convert = !(T->isHalfTy() && HalfConv);
    if (isa<BinaryOperator>(I))
      return Convert;
    if (isa<FCmpInst>(I))
      return Convert && T->isHalfTy();
    switch (ID) {
    case Intrinsic::minnum: case Intrinsic::maxnum: case Intrinsic::lrint: case Intrinsic::llrint:
      return true;
    case Intrinsic::minimum: case Intrinsic::maximum: case Intrinsic::fabs: case Intrinsic::fmuladd:
      return Convert;
    default:
      return Convert && !mathName(ID).empty();
    }
  }

  // The type that decides about I: of the operand for a comparison and a
  // conversion to an integer.
  static Type *opType(Instruction &I) {
    Type *T = I.getOperand(0)->getType()->getScalarType();
    return T;
  }

  bool needs(Instruction &I) {
    Type *R = I.getType()->getScalarType();
    if (!I.getNumOperands())
      return false;
    Type *T = opType(I);
    if (auto *BO = dyn_cast<BinaryOperator>(&I)) {
      switch (BO->getOpcode()) {
      case Instruction::UDiv: case Instruction::SDiv:
      case Instruction::URem: case Instruction::SRem:
        return wide(R) && (I.getType()->isVectorTy() || !dividesInline(*BO));
      case Instruction::FRem:
        return true;
      case Instruction::FAdd: case Instruction::FSub:
      case Instruction::FMul: case Instruction::FDiv:
        return R->isFP128Ty() || promotes(I, R);
      default:
        return false;
      }
    }
    if (isa<FCmpInst>(I))
      return (T->isFP128Ty() || promotes(I, T)) && cast<FCmpInst>(I).getPredicate() != FCmpInst::FCMP_TRUE &&
             cast<FCmpInst>(I).getPredicate() != FCmpInst::FCMP_FALSE;
    bool HalfCall = !Arm64 && !Half && !HalfConv;
    switch (I.getOpcode()) {
    case Instruction::SIToFP: case Instruction::UIToFP:
      return wide(T) || R->isFP128Ty() || (R->isHalfTy() && HalfCall) || (R->isBFloatTy() && !Arm64);
    case Instruction::FPToSI: case Instruction::FPToUI:
      return wide(R) || T->isFP128Ty() || (T->isHalfTy() && HalfCall);
    case Instruction::FPExt:
      return R->isFP128Ty() || (T->isHalfTy() && (HalfCall || R->isX86_FP80Ty()));
    case Instruction::FPTrunc:
      return T->isFP128Ty() || (R->isHalfTy() && !Arm64 && !Half && (HalfCall || !T->isFloatTy())) ||
             (R->isHalfTy() && T->isX86_FP80Ty()) || (R->isBFloatTy() && !Arm64);
    default:
      break;
    }
    if (auto *II = dyn_cast<IntrinsicInst>(&I)) {
      Intrinsic::ID ID = II->getIntrinsicID();
      if (ID == Intrinsic::fptosi_sat || ID == Intrinsic::fptoui_sat)
        return wide(R) || T->isFP128Ty() || (T->isHalfTy() && HalfCall);
      if (ID == Intrinsic::smul_with_overflow)
        return Arm64 && T->isIntegerTy(128);
      if (T->isFloatingPointTy())
        return mathCall(ID, T) || promotes(I, T) || (ID == Intrinsic::fmuladd && T->isFP128Ty());
    }
    return false;
  }

  Value *push(Value *V) {
    if (auto *I = dyn_cast<Instruction>(V))
      Work.push_back(I);
    return V;
  }

  // The operation I on other operands, all converted from one type.
  Value *again(IRBuilder<> &B, Instruction &I, ArrayRef<Value *> Ops) {
    if (auto *BO = dyn_cast<BinaryOperator>(&I))
      return push(B.CreateBinOp(BO->getOpcode(), Ops[0], Ops[1]));
    if (auto *Cmp = dyn_cast<FCmpInst>(&I))
      return push(B.CreateFCmp(Cmp->getPredicate(), Ops[0], Ops[1]));
    auto &II = cast<IntrinsicInst>(I);
    // The overloaded types: of the result, of the operand if that differs, and
    // of an integer operand (powi, ldexp) or result (frexp).
    SmallVector<Type *, 2> Types;
    switch (II.getIntrinsicID()) {
    case Intrinsic::lround: case Intrinsic::llround: case Intrinsic::lrint: case Intrinsic::llrint:
    case Intrinsic::fptosi_sat: case Intrinsic::fptoui_sat:
      Types = {II.getType()->getScalarType(), Ops[0]->getType()};
      break;
    case Intrinsic::powi: case Intrinsic::ldexp:
      Types = {Ops[0]->getType(), Ops[1]->getType()};
      break;
    case Intrinsic::frexp:
      Types = {Ops[0]->getType(), cast<StructType>(II.getType())->getElementType(1)->getScalarType()};
      break;
    default:
      Types = {Ops[0]->getType()};
    }
    return push(B.CreateIntrinsic(II.getIntrinsicID(), Types, Ops));
  }

  static unsigned operands(Instruction &I) {
    auto *II = dyn_cast<IntrinsicInst>(&I);
    return II ? II->arg_size() : I.getNumOperands();
  }

  Value *scalarize(IRBuilder<> &B, Instruction &I, FixedVectorType *VT) {
    if (isa<StructType>(I.getType()))
      return nullptr; // frexp of a vector: goc-llc will report it
    Type *R = I.getType()->getScalarType();
    Value *Out = PoisonValue::get(FixedVectorType::get(R, VT->getNumElements()));
    for (unsigned L = 0; L < VT->getNumElements(); ++L) {
      SmallVector<Value *, 3> Ops;
      for (unsigned K = 0; K < operands(I); ++K) {
        Value *Op = I.getOperand(K);
        Ops.push_back(Op->getType()->isVectorTy() ? B.CreateExtractElement(Op, L) : Op);
      }
      Value *V = isa<CastInst>(I) ? push(B.CreateCast(cast<CastInst>(I).getOpcode(), Ops[0], R))
                                  : again(B, I, Ops);
      Out = B.CreateInsertElement(Out, V, L);
    }
    return Out;
  }

  Value *compare(IRBuilder<> &B, FCmpInst &I) {
    Value *X = I.getOperand(0), *Y = I.getOperand(1);
    auto Cmp = [&](StringRef Name, CmpInst::Predicate P) {
      return B.CreateICmp(P, call(B, "__" + Name + "tf2", Int(32), {X, Y}), B.getInt32(0));
    };
    // The function answers for a NaN such that the comparison is false: __gt
    // and __ge with a negative number, the others with a positive one.
    switch (I.getPredicate()) {
    case FCmpInst::FCMP_OEQ: return Cmp("eq", CmpInst::ICMP_EQ);
    case FCmpInst::FCMP_UNE: return Cmp("ne", CmpInst::ICMP_NE);
    case FCmpInst::FCMP_OLT: return Cmp("lt", CmpInst::ICMP_SLT);
    case FCmpInst::FCMP_OLE: return Cmp("le", CmpInst::ICMP_SLE);
    case FCmpInst::FCMP_OGT: return Cmp("gt", CmpInst::ICMP_SGT);
    case FCmpInst::FCMP_OGE: return Cmp("ge", CmpInst::ICMP_SGE);
    case FCmpInst::FCMP_UGE: return Cmp("lt", CmpInst::ICMP_SGE);
    case FCmpInst::FCMP_UGT: return Cmp("le", CmpInst::ICMP_SGT);
    case FCmpInst::FCMP_ULE: return Cmp("gt", CmpInst::ICMP_SLE);
    case FCmpInst::FCMP_ULT: return Cmp("ge", CmpInst::ICMP_SLT);
    case FCmpInst::FCMP_UNO: return Cmp("unord", CmpInst::ICMP_NE);
    case FCmpInst::FCMP_ORD: return Cmp("unord", CmpInst::ICMP_EQ);
    case FCmpInst::FCMP_UEQ:
      return B.CreateOr(Cmp("unord", CmpInst::ICMP_NE), Cmp("eq", CmpInst::ICMP_EQ));
    case FCmpInst::FCMP_ONE:
      return B.CreateAnd(Cmp("unord", CmpInst::ICMP_EQ), Cmp("eq", CmpInst::ICMP_NE));
    default: return nullptr;
    }
  }

  Value *convert(IRBuilder<> &B, CastInst &I) {
    Value *X = I.getOperand(0);
    Type *T = X->getType(), *R = I.getType(), *Flt = Type::getFloatTy(C);
    bool Signed = I.getOpcode() == Instruction::SIToFP || I.getOpcode() == Instruction::FPToSI;
    // The integer types that the functions are for.
    auto Full = [&](Type *Ty) {
      unsigned W = Ty->getIntegerBitWidth();
      return Int(W <= 32 ? 32 : W <= 64 ? 64 : 128);
    };
    switch (I.getOpcode()) {
    case Instruction::SIToFP: case Instruction::UIToFP:
      if (small(R) && !(R->isHalfTy() && wide(T) && !Arm64)) // as LLVM does, rounding twice
        return push(B.CreateFPTrunc(push(B.CreateCast(I.getOpcode(), X, Flt)), R));
      if (Full(T) != T)
        X = B.CreateIntCast(X, Full(T), Signed);
      return call(B, Twine(Signed ? "__float" : "__floatun") + mode(X->getType()) + mode(R), R, {X});
    case Instruction::FPToSI: case Instruction::FPToUI: {
      if (small(T))
        return push(B.CreateCast(I.getOpcode(), push(B.CreateFPExt(X, Flt)), R));
      Type *W = Full(R);
      Value *V = call(B, Twine(Signed ? "__fix" : "__fixuns") + mode(T) + mode(W), W, {X});
      return W == R ? V : B.CreateTrunc(V, R);
    }
    case Instruction::FPExt:
      if (T->isHalfTy() && R->isDoubleTy())
        return B.CreateFPExt(push(B.CreateFPExt(X, Flt)), R);
      if (T->isBFloatTy())
        return push(B.CreateFPExt(B.CreateFPExt(X, Flt), R));
      return call(B, Twine("__extend") + mode(T) + mode(R) + "2", R, {X});
    case Instruction::FPTrunc:
      return call(B, Twine("__trunc") + mode(T) + mode(R) + "2", R, {X});
    default:
      return nullptr;
    }
  }

  Value *promote(IRBuilder<> &B, Instruction &I) {
    Type *T = opType(I), *Flt = Type::getFloatTy(C);
    SmallVector<Value *, 3> Ops;
    for (unsigned K = 0; K < operands(I); ++K) {
      Value *Op = I.getOperand(K);
      Ops.push_back(Op->getType() == T ? push(B.CreateFPExt(Op, Flt)) : Op);
    }
    Value *V = again(B, I, Ops);
    if (auto *ST = dyn_cast<StructType>(I.getType())) { // frexp
      Value *Frac = push(B.CreateFPTrunc(B.CreateExtractValue(V, 0), T));
      Value *S = B.CreateInsertValue(PoisonValue::get(ST), Frac, 0);
      return B.CreateInsertValue(S, B.CreateExtractValue(V, 1), 1);
    }
    return I.getType() == T ? push(B.CreateFPTrunc(V, T)) : V;
  }

  // A conversion that saturates, as TargetLowering::expandFP_TO_INT_SAT does it.
  Value *saturate(IRBuilder<> &B, IntrinsicInst &I) {
    Value *X = I.getArgOperand(0);
    Type *T = X->getType(), *R = I.getType();
    bool Signed = I.getIntrinsicID() == Intrinsic::fptosi_sat;
    unsigned W = R->getIntegerBitWidth();
    auto Limit = [&](const APInt &V) {
      APFloat At(T->getFltSemantics());
      At.convertFromAPInt(V, Signed, APFloat::rmTowardZero);
      return ConstantFP::get(T, At);
    };
    APInt Min = Signed ? APInt::getSignedMinValue(W) : APInt::getMinValue(W);
    APInt Max = Signed ? APInt::getSignedMaxValue(W) : APInt::getMaxValue(W);
    // What is out of range is poison, and not selected.
    Value *V = push(B.CreateCast(Signed ? Instruction::FPToSI : Instruction::FPToUI, X, R));
    V = B.CreateSelect(push(B.CreateFCmpULT(X, Limit(Min))), ConstantInt::get(R, Min), V);
    V = B.CreateSelect(push(B.CreateFCmpOGT(X, Limit(Max))), ConstantInt::get(R, Max), V);
    return Signed ? B.CreateSelect(push(B.CreateFCmpUNO(X, X)), ConstantInt::get(R, 0), V) : V;
  }

  Value *math(IRBuilder<> &B, IntrinsicInst &I) {
    Intrinsic::ID ID = I.getIntrinsicID();
    Value *X = I.getArgOperand(0);
    Type *T = X->getType();
    auto Local = [&](Type *Of) {
      IRBuilder<> E(&*F.getEntryBlock().getFirstInsertionPt());
      return E.CreateAlloca(Of, nullptr, "goc.result");
    };
    if (ID == Intrinsic::fptosi_sat || ID == Intrinsic::fptoui_sat)
      return saturate(B, I);
    if (ID == Intrinsic::smul_with_overflow) {
      AllocaInst *Over = Local(Int(32));
      Value *V = call(B, "__muloti4", T, {X, I.getArgOperand(1), Over});
      Value *S = B.CreateInsertValue(PoisonValue::get(I.getType()), V, 0);
      return B.CreateInsertValue(S, B.CreateIsNotNull(B.CreateLoad(Int(32), Over)), 1);
    }
    if (ID == Intrinsic::fmuladd)
      return push(B.CreateFAdd(push(B.CreateFMul(X, I.getArgOperand(1))), I.getArgOperand(2)));
    if (ID == Intrinsic::powi) {
      if (!I.getArgOperand(1)->getType()->isIntegerTy(32))
        return nullptr;
      return call(B, "__powi" + mode(T) + "2", T, {X, I.getArgOperand(1)});
    }
    std::string Name = (mathName(ID) + suffix(T)).str();
    if (ID == Intrinsic::frexp) {
      Type *IT = cast<StructType>(I.getType())->getElementType(1);
      if (!IT->isIntegerTy(32))
        return nullptr;
      AllocaInst *Exp = Local(IT);
      Value *Frac = call(B, Name, T, {X, Exp});
      Value *S = B.CreateInsertValue(PoisonValue::get(I.getType()), Frac, 0);
      return B.CreateInsertValue(S, B.CreateLoad(IT, Exp), 1);
    }
    SmallVector<Value *, 3> Args(I.args());
    if ((ID == Intrinsic::ldexp && !Args[1]->getType()->isIntegerTy(32)) ||
        (!I.getType()->isFloatingPointTy() && !I.getType()->isIntegerTy(64)))
      return nullptr;
    return call(B, Name, I.getType(), Args);
  }

  Value *rewrite(IRBuilder<> &B, Instruction &I) {
    if (auto *VT = dyn_cast<FixedVectorType>(I.getOperand(0)->getType()))
      return scalarize(B, I, VT);
    Type *T = opType(I);
    if (promotes(I, T))
      return promote(B, I);
    if (auto *BO = dyn_cast<BinaryOperator>(&I)) {
      Value *X = I.getOperand(0), *Y = I.getOperand(1);
      Type *R = I.getType();
      StringRef Name;
      switch (BO->getOpcode()) {
      case Instruction::FRem: return call(B, "fmod" + suffix(R), R, {X, Y});
      case Instruction::FAdd: return call(B, "__addtf3", R, {X, Y});
      case Instruction::FSub: return call(B, "__subtf3", R, {X, Y});
      case Instruction::FMul: return call(B, "__multf3", R, {X, Y});
      case Instruction::FDiv: return call(B, "__divtf3", R, {X, Y});
      case Instruction::UDiv: Name = "__udivti3"; break;
      case Instruction::SDiv: Name = "__divti3"; break;
      case Instruction::URem: Name = "__umodti3"; break;
      default: Name = "__modti3"; break;
      }
      bool Signed = Name == "__divti3" || Name == "__modti3";
      if (!R->isIntegerTy(128)) { // _BitInt(100)
        X = B.CreateIntCast(X, Int(128), Signed);
        Y = B.CreateIntCast(Y, Int(128), Signed);
        return B.CreateTrunc(call(B, Name, Int(128), {X, Y}), R);
      }
      return call(B, Name, R, {X, Y});
    }
    if (auto *Cmp = dyn_cast<FCmpInst>(&I))
      return compare(B, *Cmp);
    if (auto *Cast = dyn_cast<CastInst>(&I))
      return convert(B, *Cast);
    return math(B, cast<IntrinsicInst>(I));
  }

public:
  Rewriter(Function &F, bool Optimize)
      : F(F), M(*F.getParent()), C(F.getContext()), Arm64(gocArchArm64(M)), Optimize(Optimize) {
    StringRef Features = F.getFnAttribute("target-features").getValueAsString();
    auto Has = [&](std::initializer_list<const char *> Names) {
      SmallVector<StringRef, 32> List;
      Features.split(List, ',');
      return any_of(Names, [&](const char *N) { return is_contained(List, StringRef(N)); });
    };
    bool Avx512 = Has({"+avx512f"}), Avx2 = Avx512 || Has({"+avx2"}), Avx = Avx2 || Has({"+avx"});
    Half = Arm64 ? Has({"+fullfp16"}) : Has({"+avx512fp16"});
    HalfConv = Half || Avx512 || Has({"+f16c"});
    Round = Avx || Has({"+sse4.1", "+sse4.2"});
    Fma = Avx512 || Has({"+fma", "+fma4"});
  }

  bool run() {
    bool Changed = false;
    for (Instruction &I : instructions(F)) {
      if (auto *CB = dyn_cast<CallInst>(&I); CB && !isa<IntrinsicInst>(CB)) {
        // The backend knows sin() and floor() by name and makes nodes of them,
        // which become calls again.
        Function *Callee = CB->getCalledFunction();
        Type *T = CB->getType();
        if (!Callee || !T->isFloatingPointTy() || !CB->onlyReadsMemory() || CB->isNoBuiltin())
          continue;
        StringRef Name = Callee->getName();
        if (!T->isDoubleTy() && !Name.consume_back(suffix(T)))
          continue;
        Intrinsic::ID ID = mathIntrinsic(Name);
        if (ID != Intrinsic::not_intrinsic && mathCall(ID, T)) {
          CB->addFnAttr(Attribute::NoBuiltin);
          Changed = true;
        }
        continue;
      }
      if (needs(I))
        Work.push_back(&I);
    }
    while (!Work.empty()) {
      Instruction *I = Work.pop_back_val();
      if (!needs(*I))
        continue;
      IRBuilder<> B(I);
      Value *V = rewrite(B, *I);
      if (!V)
        continue;
      if (auto *N = dyn_cast<Instruction>(V); N && I->hasName())
        N->takeName(I);
      I->replaceAllUsesWith(V);
      I->eraseFromParent();
      Changed = true;
    }
    return Changed;
  }
};

} // namespace

bool explicitLibcalls(Function &F, bool Optimize) { return Rewriter(F, Optimize).run(); }

} // namespace goc::sm
