//===- SemaGocColors.cpp - goc pointer-color Sema (in-tree) ---------------===//
//
// Contract (docs/language.md in the goc tree, v0.2.4):
//   sptr to non-stack cptr/auto T* storage promotes that storage to uptr in
//   the IR pass; unsupported escapes and raw sptr returns remain hard errors.
//
// Attr.td defines GocCPtr/SPtr/UPtr/AutoPtr/GPtr with SimpleHandler=1.
// This file:
//   1. Mirrors Goc*Attr → AnnotateAttr("goc.color.*") so CodeGen emits
//      llvm.var.annotation / llvm.global.annotations for the IR pass. MirrorGocColorAttrs runs from ParseAST before
//      HandleTopLevelDecl. CodeGen is incremental, so the end-of-TU mirror
//      is too late for IR.
//   2. Runs AST escape analysis at end of TU (same rules as GocClangPlugin).
//===----------------------------------------------------------------------===//

#include "clang/AST/ASTContext.h"
#include "clang/AST/Attr.h"
#include "clang/AST/DeclCXX.h"
#include "clang/AST/RecordLayout.h"
#include "clang/AST/Expr.h"
#include "clang/AST/RecursiveASTVisitor.h"
#include "clang/AST/Stmt.h"
#include "clang/AST/Type.h"
#include "clang/Basic/Diagnostic.h"
#include "clang/Sema/Sema.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/StringSwitch.h"

using namespace clang;

namespace {

enum class GocColor : uint8_t {
  None = 0,
  Auto,
  CPtr,
  SPtr,
  UPtr,
  GPtr,
};

static GocColor parseColorToken(StringRef S) {
  // A gofunc annotation carries its layout after the color:
  // goc.color.gptr|<result>|<param 0>|... (see mirrorGocAttrsToAnnotate).
  S = S.split('|').first;
  return llvm::StringSwitch<GocColor>(S)
      .Cases("goc.color.cptr", "cptr", "goc_cptr", GocColor::CPtr)
      .Cases("goc.color.sptr", "sptr", "goc_sptr", GocColor::SPtr)
      .Cases("goc.color.uptr", "uptr", "goc_uptr", GocColor::UPtr)
      .Cases("goc.color.auto", "auto", "auto_ptr", "goc_auto_ptr", GocColor::Auto)
      .Cases("goc.color.gptr", "gptr", "goc_gptr", GocColor::GPtr)
      .Default(GocColor::None);
}

static const char *colorAnnotate(GocColor C) {
  switch (C) {
  case GocColor::CPtr:
    return "goc.color.cptr";
  case GocColor::SPtr:
    return "goc.color.sptr";
  case GocColor::UPtr:
    return "goc.color.uptr";
  case GocColor::Auto:
    return "goc.color.auto";
  case GocColor::GPtr:
    return "goc.color.gptr";
  case GocColor::None:
    return nullptr;
  }
  return nullptr;
}

static const char *colorName(GocColor C) {
  switch (C) {
  case GocColor::CPtr:
    return "cptr";
  case GocColor::SPtr:
    return "sptr";
  case GocColor::UPtr:
    return "uptr";
  case GocColor::Auto:
    return "auto_ptr";
  case GocColor::GPtr:
    return "gptr";
  case GocColor::None:
    return "none";
  }
  return "?";
}

static GocColor colorFromGocAttr(const Decl *D) {
  if (!D)
    return GocColor::None;
  if (D->hasAttr<GocCPtrAttr>())
    return GocColor::CPtr;
  if (D->hasAttr<GocSPtrAttr>())
    return GocColor::SPtr;
  if (D->hasAttr<GocUPtrAttr>())
    return GocColor::UPtr;
  if (D->hasAttr<GocAutoPtrAttr>())
    return GocColor::Auto;
  if (D->hasAttr<GocGPtrAttr>())
    return GocColor::GPtr;
  return GocColor::None;
}

static GocColor colorFromDecl(const Decl *D) {
  if (!D)
    return GocColor::None;
  GocColor FromGoc = colorFromGocAttr(D);
  if (FromGoc != GocColor::None)
    return FromGoc;
  for (const auto *A : D->specific_attrs<AnnotateAttr>()) {
    GocColor C = parseColorToken(A->getAnnotation());
    if (C != GocColor::None)
      return C;
  }
  return GocColor::None;
}

static bool hasColorAnnotate(const Decl *D, StringRef Want) {
  for (const auto *A : D->specific_attrs<AnnotateAttr>()) {
    if (A->getAnnotation() == Want)
      return true;
  }
  return false;
}

static std::string gocTypeDesc(ASTContext &Ctx, QualType T);

// typedefColor: the color of the typedef T names (through typedefs), e.g.
// gptr for `typedef gofunc(binop) binop_go; binop_go f;`. The attribute
// sits on the typedef, so without this f would carry no color at all: a
// typedef name with a color means the same as the color macro written at
// the declaration.
static GocColor typedefColor(QualType Q) {
  for (int I = 0; I < 32 && !Q.isNull(); ++I) {
    const Type *Ty = Q.getTypePtr();
    if (const auto *E = dyn_cast<ElaboratedType>(Ty)) {
      Q = E->getNamedType();
    } else if (const auto *P = dyn_cast<ParenType>(Ty)) {
      Q = P->getInnerType();
    } else if (const auto *A = dyn_cast<AttributedType>(Ty)) {
      Q = A->getModifiedType();
    } else if (const auto *TT = dyn_cast<TypedefType>(Ty)) {
      GocColor C = colorFromGocAttr(TT->getDecl());
      if (C != GocColor::None)
        return C;
      Q = TT->getDecl()->getUnderlyingType();
    } else {
      break;
    }
  }
  return GocColor::None;
}

// declType: the type a decl's color applies to (a function's: its result).
static QualType declType(const Decl *D) {
  if (const auto *FD = dyn_cast<FunctionDecl>(D))
    return FD->getReturnType();
  if (const auto *VD = dyn_cast<ValueDecl>(D))
    return VD->getType();
  if (const auto *TD = dyn_cast<TypedefNameDecl>(D))
    return TD->getUnderlyingType();
  return QualType();
}

static const FunctionType *gocFuncValueType(QualType T);

// gofuncDesc: "|<result>|<param 0>|..." of a Go func value's C signature in
// the __go_extern descriptor syntax, or "" if T is not a prototyped
// function pointer.
static std::string gofuncDesc(ASTContext &Ctx, QualType T) {
  const auto *P = dyn_cast_or_null<FunctionProtoType>(gocFuncValueType(T));
  if (!P)
    return "";
  std::string D = "|" + gocTypeDesc(Ctx, P->getReturnType());
  for (QualType PT : P->getParamTypes())
    D += "|" + gocTypeDesc(Ctx, PT);
  return D;
}

/// Ensure Goc*Attr decls also carry AnnotateAttr for IR survival. A gptr
/// function pointer (gofunc) carries its C signature's layout after the
/// color, which the IR pass needs to plan the call stub: the IR has already
/// coerced or split its structs.
static void mirrorGocAttrsToAnnotate(ASTContext &Ctx, Decl *D) {
  GocColor C = colorFromGocAttr(D);
  if (C == GocColor::None && isa<DeclaratorDecl>(D))
    C = typedefColor(declType(D));
  if (C == GocColor::None)
    return;
  const char *Base = colorAnnotate(C);
  if (!Base)
    return;
  // A signature that depends on a template parameter has no layout yet. The
  // attribute is cloned into the instantiation, which is described itself.
  if (C == GocColor::GPtr)
    if (const FunctionType *FT = gocFuncValueType(declType(D));
        FT && FT->isDependentType())
      return;
  std::string Ann = Base;
  if (C == GocColor::GPtr)
    Ann += gofuncDesc(Ctx, declType(D));
  if (hasColorAnnotate(D, Ann))
    return;
  D->addAttr(AnnotateAttr::Create(Ctx, Ann, nullptr, 0, D->getSourceRange()));
}

static GocColor colorOfExpr(const Expr *E) {
  if (!E)
    return GocColor::None;
  E = E->IgnoreParenImpCasts();

  if (const auto *DRE = dyn_cast<DeclRefExpr>(E))
    return colorFromDecl(DRE->getDecl());

  if (const auto *UO = dyn_cast<UnaryOperator>(E)) {
    if (UO->getOpcode() == UO_AddrOf) {
      if (const auto *DRE =
              dyn_cast<DeclRefExpr>(UO->getSubExpr()->IgnoreParenImpCasts())) {
        if (const auto *VD = dyn_cast<VarDecl>(DRE->getDecl())) {
          GocColor C = colorFromDecl(VD);
          if (C != GocColor::None && C != GocColor::Auto)
            return C;
          // &ref is the address of what the reference names, which may be
          // anywhere, and a lambda's captures are where its closure is. (A
          // dependent type may turn out to be a reference: instantiations
          // are visited too.)
          if (VD->getType()->isReferenceType() || VD->getType()->isDependentType() ||
              DRE->refersToEnclosingVariableOrCapture())
            return GocColor::None;
          // Address of a stack object is sptr; the address of a global/static
          // object is cptr (contract 3.1: cptr covers globals / data segment).
          return VD->hasLocalStorage() ? GocColor::SPtr : GocColor::CPtr;
        }
      }
    }
  }

  if (const auto *ICE = dyn_cast<ImplicitCastExpr>(E))
    return colorOfExpr(ICE->getSubExpr());
  if (const auto *CE = dyn_cast<CastExpr>(E))
    return colorOfExpr(CE->getSubExpr());
  if (const auto *ME = dyn_cast<MemberExpr>(E))
    return colorFromDecl(ME->getMemberDecl());

  return GocColor::None;
}

static bool destIsNonStack(const Expr *LHS) {
  if (!LHS)
    return false;
  LHS = LHS->IgnoreParenImpCasts();

  if (const auto *DRE = dyn_cast<DeclRefExpr>(LHS)) {
    if (const auto *VD = dyn_cast<VarDecl>(DRE->getDecl())) {
      if (VD->hasGlobalStorage() || VD->getTLSKind() != VarDecl::TLS_None)
        return true;
      return false;
    }
  }

  if (const auto *ME = dyn_cast<MemberExpr>(LHS)) {
    const Expr *Base = ME->getBase()->IgnoreParenImpCasts();
    if (const auto *DRE = dyn_cast<DeclRefExpr>(Base)) {
      if (const auto *VD = dyn_cast<VarDecl>(DRE->getDecl())) {
        if (VD->hasGlobalStorage())
          return true;
        return false;
      }
    }
    if (ME->isArrow() || isa<UnaryOperator>(Base))
      return true;
    return destIsNonStack(Base);
  }

  if (const auto *ASE = dyn_cast<ArraySubscriptExpr>(LHS))
    return destIsNonStack(ASE->getBase());

  if (const auto *UO = dyn_cast<UnaryOperator>(LHS)) {
    if (UO->getOpcode() == UO_Deref)
      return true;
  }

  return false;
}

static GocColor colorOfLValue(const Expr *LHS) {
  if (!LHS)
    return GocColor::None;
  LHS = LHS->IgnoreParenImpCasts();
  if (const auto *DRE = dyn_cast<DeclRefExpr>(LHS))
    return colorFromDecl(DRE->getDecl());
  if (const auto *ME = dyn_cast<MemberExpr>(LHS))
    return colorFromDecl(ME->getMemberDecl());
  return GocColor::None;
}

static bool acceptsImplicitUptrStorage(const Expr *LHS) {
  if (!LHS || !LHS->getType()->isPointerType())
    return false;
  GocColor C = colorOfLValue(LHS);
  return C == GocColor::None || C == GocColor::Auto || C == GocColor::CPtr;
}

static bool isSptrValue(GocColor C) { return C == GocColor::SPtr; }

// __go_extern layout descriptors. The IR keeps only the C calling
// convention of a declaration: an AAPCS64 struct over 16 bytes is a bare
// ptr, an x86-64 one is byval, a small one is coerced to integers. The Go
// side needs the C type: goc's stub assigns Go registers per field and per
// argument (all or none). The annotation becomes
//   goc.attr.go_extern:<sym>|<result>|<param 0>|<param 1>...
// with each entry one of
//   v                         void (the result only)
//   p i1 i8 i16 i32 i64 f32 f64  a scalar (pointer, _Bool, integer, float)
//   {size,align[,!]:k@off,...}   a struct, fields flattened to scalars
//                                ("!": holds an array of 2+ elements, which
//                                Go never passes in registers)
//   ?                         no Go counterpart (union, bit-field, ...)
// Types that depend on a template parameter have no size or layout: asking
// for one recurses for ever. A signature that has one is not described; the
// signatures of the instantiations are.
static bool gocScalarDesc(ASTContext &Ctx, QualType T, std::string &Out) {
  T = T.getCanonicalType();
  if (T->isDependentType())
    return false;
  if (T->isPointerType() || T->isBlockPointerType() || T->isNullPtrType()) {
    Out = "p";
    return true;
  }
  if (T->isBooleanType()) {
    Out = "i1";
    return true;
  }
  if (T->isIntegerType()) { // includes enums and char
    uint64_t Bits = Ctx.getTypeSize(T);
    if (Bits != 8 && Bits != 16 && Bits != 32 && Bits != 64)
      return false;
    Out = "i" + std::to_string(Bits);
    return true;
  }
  if (const auto *BT = T->getAs<BuiltinType>()) {
    if (BT->getKind() == BuiltinType::Float) {
      Out = "f32";
      return true;
    }
    if (BT->getKind() == BuiltinType::Double) {
      Out = "f64";
      return true;
    }
  }
  return false;
}

static bool gocFlattenFields(ASTContext &Ctx, QualType T, uint64_t Base,
                             std::string &Out, bool &HasArray) {
  T = T.getCanonicalType();
  if (T->isDependentType())
    return false;
  std::string S;
  if (gocScalarDesc(Ctx, T, S)) {
    if (!Out.empty())
      Out += ",";
    Out += S + "@" + std::to_string(Base);
    return true;
  }
  if (const auto *AT = Ctx.getAsConstantArrayType(T)) {
    uint64_t N = AT->getSize().getZExtValue();
    if (N == 0)
      return false;
    if (N > 1)
      HasArray = true;
    uint64_t Elem = Ctx.getTypeSizeInChars(AT->getElementType()).getQuantity();
    for (uint64_t I = 0; I < N; ++I)
      if (!gocFlattenFields(Ctx, AT->getElementType(), Base + I * Elem, Out,
                            HasArray))
        return false;
    return true;
  }
  const auto *RT = T->getAs<RecordType>();
  if (!RT || RT->getDecl()->isUnion())
    return false;
  const RecordDecl *RD = RT->getDecl()->getDefinition();
  if (!RD || RD->isInvalidDecl() || RD->hasFlexibleArrayMember())
    return false;
  if (const auto *CXX = dyn_cast<CXXRecordDecl>(RD))
    if (CXX->getNumBases() || CXX->isDynamicClass())
      return false;
  const ASTRecordLayout &L = Ctx.getASTRecordLayout(RD);
  unsigned I = 0;
  for (const FieldDecl *F : RD->fields()) {
    if (F->isBitField() || F->isZeroSize(Ctx))
      return false;
    uint64_t Off = L.getFieldOffset(I++) / 8;
    if (!gocFlattenFields(Ctx, F->getType(), Base + Off, Out, HasArray))
      return false;
  }
  return true;
}

static std::string gocTypeDesc(ASTContext &Ctx, QualType T) {
  T = T.getCanonicalType();
  if (T->isVoidType())
    return "v";
  std::string S;
  if (gocScalarDesc(Ctx, T, S))
    return S;
  if (T->isDependentType() || !T->isStructureType() || T->isIncompleteType())
    return "?";
  std::string Fields;
  bool HasArray = false;
  if (!gocFlattenFields(Ctx, T, 0, Fields, HasArray) || Fields.empty())
    return "?";
  return "{" + std::to_string(Ctx.getTypeSizeInChars(T).getQuantity()) + "," +
         std::to_string(Ctx.getTypeAlignInChars(T).getQuantity()) +
         (HasArray ? ",!" : "") + ":" + Fields + "}";
}

static bool hasDependentSignature(const FunctionDecl *FD) {
  if (FD->getReturnType()->isDependentType())
    return true;
  for (const ParmVarDecl *P : FD->parameters())
    if (P->getType()->isDependentType())
      return true;
  return false;
}

/// Removes one annotation (dropAttr removes them all).
static void dropAnnotation(FunctionDecl *FD, const AnnotateAttr *Gone) {
  llvm::SmallVector<AnnotateAttr *, 4> Keep;
  for (auto *A : FD->specific_attrs<AnnotateAttr>())
    if (A != Gone)
      Keep.push_back(A);
  FD->dropAttr<AnnotateAttr>();
  for (auto *A : Keep)
    FD->addAttr(A);
}

/// Appends the layout descriptor to a __go_extern annotation (once: the
/// mirror runs per top-level decl and again at the end of the TU, and a
/// redeclaration inherits the rewritten attribute).
static void describeGoExtern(ASTContext &Ctx, FunctionDecl *FD) {
  if (hasDependentSignature(FD))
    return;
  const AnnotateAttr *Ext = nullptr;
  for (const auto *A : FD->specific_attrs<AnnotateAttr>())
    if (A->getAnnotation().starts_with("goc.attr.go_extern:"))
      Ext = A;
  if (!Ext || Ext->getAnnotation().contains('|'))
    return;
  std::string Ann = Ext->getAnnotation().str();
  Ann += "|" + gocTypeDesc(Ctx, FD->getReturnType());
  for (const ParmVarDecl *P : FD->parameters())
    Ann += "|" + gocTypeDesc(Ctx, P->getType());
  AnnotateAttr *New =
      AnnotateAttr::Create(Ctx, Ann, nullptr, 0, Ext->getRange());
  dropAnnotation(FD, Ext);
  FD->addAttr(New);
}

/// Annotates a C function other files or Go can call with the layout of its
/// signature, goc.abi|<result>|<param 0>|..., in the __go_extern syntax. The
/// Go -> C thunk (internal/lower) needs it for the same reason as a stub: the
/// IR does not say what a coerced struct ({int, int} is one i64) was made of.
/// Scalar signatures get none: their IR says it all. Declarations are
/// annotated like definitions, since a caller in another file must agree
/// with the defining file on whether the function has a thunk.
static void describeGocAbi(ASTContext &Ctx, FunctionDecl *FD) {
  if (FD->isVariadic() || !FD->hasPrototype() || !FD->isExternallyVisible() ||
      hasDependentSignature(FD))
    return;
  std::string Ann = "goc.abi|" + gocTypeDesc(Ctx, FD->getReturnType());
  for (const ParmVarDecl *P : FD->parameters())
    Ann += "|" + gocTypeDesc(Ctx, P->getType());
  // A redeclaration inherits the annotation of the first declaration, whose
  // struct type may have been incomplete there.
  const AnnotateAttr *Old = nullptr;
  for (const auto *A : FD->specific_attrs<AnnotateAttr>()) {
    if (A->getAnnotation().starts_with("goc.attr.go_extern:"))
      return; // describeGoExtern
    if (A->getAnnotation().starts_with("goc.abi|"))
      Old = A;
  }
  bool Agg = Ann.find_first_of("{?") != std::string::npos;
  if (Old ? Old->getAnnotation() == Ann : !Agg)
    return;
  if (Old)
    dropAnnotation(FD, Old);
  if (Agg)
    FD->addAttr(
        AnnotateAttr::Create(Ctx, Ann, nullptr, 0, FD->getSourceRange()));
}

class GocMirrorVisitor : public RecursiveASTVisitor<GocMirrorVisitor> {
  ASTContext &Ctx;

public:
  explicit GocMirrorVisitor(ASTContext &Ctx) : Ctx(Ctx) {}

  // An instantiation clones the attributes of its template, but a color from
  // a typedef and every layout has to be worked out for its own types.
  // Clang emits the bodies at the end of the TU, after the last visit.
  bool shouldVisitTemplateInstantiations() const { return true; }

  // CodeGen reads a function's annotation when it first refers to it, which
  // for an instantiation is in the body of its user.
  void describeUsed(const Decl *D) {
    if (auto *FD = dyn_cast_or_null<FunctionDecl>(D))
      if (FD->isTemplateInstantiation())
        describeGocAbi(Ctx, const_cast<FunctionDecl *>(FD));
  }
  bool VisitDeclRefExpr(DeclRefExpr *E) {
    describeUsed(E->getDecl());
    return true;
  }
  bool VisitMemberExpr(MemberExpr *E) {
    describeUsed(E->getMemberDecl());
    return true;
  }
  bool VisitCXXConstructExpr(CXXConstructExpr *E) {
    describeUsed(E->getConstructor());
    return true;
  }

  bool VisitVarDecl(VarDecl *VD) {
    mirrorGocAttrsToAnnotate(Ctx, VD);
    return true;
  }
  bool VisitFieldDecl(FieldDecl *FD) {
    mirrorGocAttrsToAnnotate(Ctx, FD);
    return true;
  }
  bool VisitParmVarDecl(ParmVarDecl *PD) {
    mirrorGocAttrsToAnnotate(Ctx, PD);
    return true;
  }
  bool VisitTypedefNameDecl(TypedefNameDecl *TD) {
    mirrorGocAttrsToAnnotate(Ctx, TD);
    return true;
  }
  bool VisitFunctionDecl(FunctionDecl *FD) {
    // Return-position goc_* appertains to the function (sptr(T) foo()).
    mirrorGocAttrsToAnnotate(Ctx, FD);
    describeGoExtern(Ctx, FD);
    describeGocAbi(Ctx, FD);
    return true;
  }
};

// A gptr function pointer is a Go func value (docs/language.md §8.8): C
// calls it like any function pointer and the IR pass routes the call through
// a stub that puts the value in Go's closure context register. The stub is
// planned from the layout the color annotation carries (gofuncDesc), so the
// types that cross are those of __go_extern.
static const FunctionType *gocFuncValueType(QualType T) {
  T = T.getCanonicalType();
  if (const auto *PT = T->getAs<PointerType>())
    return PT->getPointeeType()->getAs<FunctionType>();
  return nullptr;
}

class GocEscapeVisitor : public RecursiveASTVisitor<GocEscapeVisitor> {
  ASTContext &Ctx;
  DiagnosticsEngine &Diags;
  unsigned DiagSptrStore;
  unsigned DiagSptrReturn;
  unsigned DiagNoteColor;
  unsigned DiagGoFunc;
  // A template and each of its instantiations share locations: one report.
  llvm::DenseSet<SourceLocation> Reported, CheckedGoFuncs;

  void checkGoFunc(const Decl *D, QualType T, SourceLocation L) {
    if (colorFromDecl(D) != GocColor::GPtr)
      return;
    const FunctionType *FT = gocFuncValueType(T);
    if (!FT || FT->isDependentType()) // its instantiations are checked
      return;
    if (!CheckedGoFuncs.insert(L).second)
      return;
    const auto *P = dyn_cast<FunctionProtoType>(FT);
    if (!P) {
      Diags.Report(L, DiagGoFunc) << "needs a prototype";
      return;
    }
    if (P->isVariadic())
      Diags.Report(L, DiagGoFunc) << "cannot be variadic";
    // As for __go_extern: scalars, pointers and structs whose fields are
    // (goc_string, goc_slice, goc_iface, any plain struct); not unions,
    // bit-fields or flexible arrays.
    QualType R = P->getReturnType();
    if (gocTypeDesc(Ctx, R) == "?")
      Diags.Report(L, DiagGoFunc)
          << ("returns " + R.getAsString() +
              ", which has no Go counterpart (a union, bit-field or "
              "flexible array)");
    for (unsigned I = 0, E = P->getNumParams(); I != E; ++I)
      if (gocTypeDesc(Ctx, P->getParamType(I)) == "?")
        Diags.Report(L, DiagGoFunc)
            << ("takes " + P->getParamType(I).getAsString() + " as parameter " +
                std::to_string(I + 1) +
                ", which has no Go counterpart (a union, bit-field or "
                "flexible array)");
  }

public:
  explicit GocEscapeVisitor(ASTContext &Ctx)
      : Ctx(Ctx), Diags(Ctx.getDiagnostics()) {
    DiagGoFunc = Diags.getCustomDiagID(
        DiagnosticsEngine::Error,
        "goc: a Go func value (gptr function pointer) %0");
    DiagSptrStore = Diags.getCustomDiagID(
        DiagnosticsEngine::Error,
        "goc: sptr escape — destination is not a cptr/auto T* storage eligible "
        "for implicit uptr encoding (%0)");
    DiagSptrReturn = Diags.getCustomDiagID(
        DiagnosticsEngine::Error,
        "goc: sptr escape — returning stack pointer (%0) from function");
    DiagNoteColor = Diags.getCustomDiagID(DiagnosticsEngine::Note,
                                          "goc: value color here is '%0'");
  }

  bool shouldVisitTemplateInstantiations() const { return true; }

  bool VisitBinaryOperator(BinaryOperator *BO) {
    if (!BO->isAssignmentOp())
      return true;
    GocColor RHS = colorOfExpr(BO->getRHS());
    if (!isSptrValue(RHS))
      return true;
    bool NonStack = destIsNonStack(BO->getLHS());
    GocColor DestColor = colorOfLValue(BO->getLHS());
    if (acceptsImplicitUptrStorage(BO->getLHS()) &&
        (NonStack || DestColor == GocColor::CPtr))
      return true; // the IR pass encodes this store and decodes T* loads
    if (!NonStack || !Reported.insert(BO->getExprLoc()).second)
      return true;
    Diags.Report(BO->getExprLoc(), DiagSptrStore) << colorName(RHS);
    Diags.Report(BO->getRHS()->getExprLoc(), DiagNoteColor) << colorName(RHS);
    return true;
  }

  bool VisitDeclaratorDecl(DeclaratorDecl *DD) {
    if (auto *FD = dyn_cast<FunctionDecl>(DD))
      checkGoFunc(FD, FD->getReturnType(), FD->getLocation());
    else
      checkGoFunc(DD, DD->getType(), DD->getLocation());
    return true;
  }

  bool VisitTypedefNameDecl(TypedefNameDecl *TD) {
    checkGoFunc(TD, TD->getUnderlyingType(), TD->getLocation());
    return true;
  }

  bool VisitVarDecl(VarDecl *VD) {
    if (!VD->hasInit())
      return true;
    if (!VD->hasGlobalStorage())
      return true;
    GocColor RHS = colorOfExpr(VD->getInit());
    if (!isSptrValue(RHS) || !Reported.insert(VD->getLocation()).second)
      return true;
    Diags.Report(VD->getLocation(), DiagSptrStore) << colorName(RHS);
    return true;
  }

  bool VisitReturnStmt(ReturnStmt *RS) {
    const Expr *RV = RS->getRetValue();
    if (!RV)
      return true;
    GocColor C = colorOfExpr(RV);
    if (!isSptrValue(C) || !Reported.insert(RS->getReturnLoc()).second)
      return true;
    Diags.Report(RS->getReturnLoc(), DiagSptrReturn) << colorName(C);
    return true;
  }
};

} // namespace

namespace clang {
void MirrorGocColorAttrs(ASTContext &Ctx, Decl *D) {
  if (!D)
    return;
  GocMirrorVisitor Mirror(Ctx);
  Mirror.TraverseDecl(D);
}
} // namespace clang

void Sema::DiagnoseGocColorEscapes() {
  // Attr.td Goc* types are generated after tablegen; until then this TU may
  // fail to compile if Attrs are missing — they are present in this tree.
  TranslationUnitDecl *TU = Context.getTranslationUnitDecl();
  if (!TU)
    return;

  GocMirrorVisitor Mirror(Context);
  Mirror.TraverseDecl(TU);

  GocEscapeVisitor Escape(Context);
  Escape.TraverseDecl(TU);
}
