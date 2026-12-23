//===- CEShadowClassify.cpp - which C locals go to the shadow stack -===//
//
// The classification of docs/design/shadow-stack.md §4; CEShadow.cpp has
// the overview and the lowering.

#include "CEShadow.h"
#include "llvm/TargetParser/Triple.h"

namespace goc::ce {

namespace {

// The C library function a symbol implements: goc names the C body of an
// exported function NAME.impl.
StringRef libcName(StringRef N) {
  N.consume_back(".impl");
  return N;
}

// Callees outside the module that never put a pointer argument in memory,
// not even while they run.
//
// "Does not keep it after the call" (LLVM's nocapture, which it infers from
// the name for most of libc) is not enough: vsnprintf(buf, ...) may well
// store buf in a struct for the time of the call. When that struct is on the
// shadow stack or in the heap nobody rebases the stored address when the
// goroutine stack moves. A pointer that stays in registers and spill slots
// is rebased. So this lists only functions that walk memory or write one
// scalar through the pointer; stdio, strtol and the rest are left out.
bool keepsPointerInRegisters(StringRef N) {
  static const char *const Names[] = {
      "memcpy", "memmove", "memset",  "memcmp",  "bcmp",    "memchr",
      "strlen", "strnlen", "strcmp",  "strncmp", "strcpy",  "strncpy",
      "strcat", "strncat", "strchr",  "strrchr", "strstr",  "frexp",
      "frexpf", "modf",    "modff",   "remquo",  "remquof", "sincos",
      "sincosf",
  };
  N = libcName(N);
  for (const char *Name : Names)
    if (N == Name)
      return true;
  return false;
}

// Library calls whose result points into a pointer argument.
bool returnsDerived(StringRef N) {
  N = libcName(N);
  return N == "strchr" || N == "strrchr" || N == "strstr" || N == "memchr" ||
         N == "strcpy" || N == "strncpy" || N == "strcat" || N == "strncat" ||
         N == "memcpy" || N == "memmove" || N == "memset";
}

// struct __va_list on arm64, struct __va_list_tag[1] on x86-64.
bool isVaListType(Type *T) {
  while (auto *AT = dyn_cast<ArrayType>(T))
    T = AT->getElementType();
  auto *ST = dyn_cast<StructType>(T);
  return ST && ST->hasName() && ST->getName().contains("__va_list");
}

// Can the body of F seen here say what a call of it in Caller does with a
// pointer? Not if it is another function's (a declaration, an interposable or
// an available_externally definition: the one that runs is compiled elsewhere,
// for callers that keep their escaping locals off the stack). And a weak
// Caller is compiled in every file that uses it, the linker keeps any one of
// the copies, and all of them must agree on what escapes: only the bodies every
// one of those files has count, not those of ordinary functions or explicit
// instantiations, which the others may only see declared.
bool bodyDecides(const Function &F, const Function &Caller) {
  if (F.isDeclaration() || F.isInterposable() || F.hasAvailableExternallyLinkage())
    return false;
  return !Caller.isWeakForLinker() || F.hasLocalLinkage() || F.hasLinkOnceODRLinkage();
}

// Is the result buffer (sret) argument ArgNo of F only an ABI detail, so that
// F may build the result elsewhere and copy it there? In C, yes. A C++
// class can see where it lives: its constructor may keep `this`, and a
// returned object is built in the caller's variable (copy elision). So the
// buffer of a function with C++ linkage is an ordinary pointer argument, for
// the caller and for F: when F lets it escape, the caller's variable moves.
bool copiedResult(const Function &F) { return !F.getName().starts_with("_Z"); }

bool isDynScopeCall(StringRef N) {
  return N == "goc_dynalloc" || N == "goc_dynrelease" || N == "goc_dynsave" ||
         N == "goc_dynrestore";
}

// The object a pointer is computed from: through casts, GEPs and
// ptr.annotation.
Value *baseOf(Value *V) {
  for (unsigned Depth = 0; Depth < 64; ++Depth) {
    V = V->stripPointerCasts();
    if (auto *GEP = dyn_cast<GEPOperator>(V)) {
      V = GEP->getPointerOperand();
      continue;
    }
    if (auto *II = dyn_cast<IntrinsicInst>(V))
      if (II->getIntrinsicID() == Intrinsic::ptr_annotation ||
          II->getIntrinsicID() == Intrinsic::launder_invariant_group ||
          II->getIntrinsicID() == Intrinsic::strip_invariant_group) {
        V = II->getArgOperand(0);
        continue;
      }
    break;
  }
  return V;
}

// What a __go_extern stub's IR argument is, from the C signature goc's clang
// writes into the annotation (internal/lower/go_extern_plan.go maps the same
// way).
enum class XRole : uint8_t {
  Value,       // a C scalar or a piece of a coerced struct: Go gets the value
  Sret,        // the result buffer: Go only writes it
  SretGoPtrs,  // ... and the result holds pointers Go hands back
  AggIndirect, // pointer to a copy of a by-value struct: Go reads the copy
};

struct XEntry {
  bool Agg = false;
  uint64_t Size = 0;
  bool Ptrs = false;
};

XEntry parseXEntry(StringRef E) {
  XEntry X;
  if (!E.starts_with("{"))
    return X;
  X.Agg = true;
  StringRef Body = E.drop_front();
  StringRef SizeStr = Body.take_until([](char c) { return c == ','; });
  SizeStr.getAsInteger(10, X.Size);
  X.Ptrs = E.contains(":p@") || E.contains(",p@");
  return X;
}

// Roles of F's IR arguments, or empty when they cannot be matched up.
SmallVector<XRole, 8> goExternRoles(Function &F, StringRef Desc, bool A64) {
  SmallVector<XRole, 8> Roles;
  SmallVector<StringRef, 8> Entries;
  Desc.split(Entries, '|');
  if (Entries.empty())
    return {};
  XEntry Ret = parseXEntry(Entries[0]);
  unsigned IR = 0, N = F.arg_size();
  if (N > 0 && F.hasParamAttribute(0, Attribute::StructRet)) {
    Roles.push_back(Ret.Ptrs ? XRole::SretGoPtrs : XRole::Sret);
    IR = 1;
  }
  for (unsigned I = 1; I < Entries.size(); ++I) {
    if (IR >= N)
      return {};
    XEntry X = parseXEntry(Entries[I]);
    Type *T = F.getArg(IR)->getType();
    if (!X.Agg) {
      Roles.push_back(XRole::Value);
      ++IR;
      continue;
    }
    if (F.hasParamAttribute(IR, Attribute::ByVal) ||
        (A64 && T->isPointerTy() && X.Size > 16)) {
      Roles.push_back(XRole::AggIndirect);
      ++IR;
      continue;
    }
    bool ScalarPiece = T->isIntegerTy() || T->isPointerTy() || T->isFloatingPointTy();
    unsigned Pieces = (!A64 && ScalarPiece) ? (X.Size + 7) / 8 : 1;
    for (unsigned K = 0; K < Pieces; ++K)
      Roles.push_back(XRole::Value);
    IR += Pieces;
  }
  if (IR != N)
    return {};
  return Roles;
}

struct Shadow : ShadowClasses {
  Module &M;
  ColorEscapeState &S;
  const DataLayout &DL;
  // __go_extern declarations (and gofunc stubs) -> roles of their IR args.
  DenseMap<const Function *, SmallVector<XRole, 8>> GoExtern;

  // A pointer stored into the local may be returned by its function.
  DenseSet<Value *> RetContents;
  DenseSet<Value *> SptrContents;   // ... given to the explicit sptr API
  // A pointer read out of the local has its own contents leaked (x reaches a
  // global through gp = *pp, with pp = &p and p = &x).
  DenseSet<Value *> DerefContents;
  DenseSet<const Argument *> Captures, ArgContents, Returned;
  // Locals that may hold Go pointers (pinned: the collector does not scan the
  // shadow stack).
  DenseSet<Value *> GoHolders;
  bool Changed = false;

  Shadow(Module &M, ColorEscapeState &S) : M(M), S(S), DL(M.getDataLayout()) {
    bool A64 = Triple(M.getTargetTriple()).isAArch64();
    GlobalVariable *GA = M.getNamedGlobal("llvm.global.annotations");
    auto *CA = GA ? dyn_cast<ConstantArray>(GA->getInitializer()) : nullptr;
    for (unsigned I = 0; CA && I < CA->getNumOperands(); ++I) {
      auto *E = dyn_cast<ConstantStruct>(CA->getOperand(I));
      if (!E || E->getNumOperands() < 2)
        continue;
      auto *F = dyn_cast<Function>(E->getOperand(0)->stripPointerCasts());
      auto *SG = dyn_cast<GlobalVariable>(E->getOperand(1)->stripPointerCasts());
      auto *Str = SG && SG->hasInitializer()
                      ? dyn_cast<ConstantDataArray>(SG->getInitializer())
                      : nullptr;
      if (!F || !Str || !Str->isCString())
        continue;
      StringRef Text = Str->getAsCString();
      if (!Text.consume_front("goc.attr.go_extern:"))
        continue;
      size_t Bar = Text.find('|');
      GoExtern[F] = Bar == StringRef::npos
                        ? SmallVector<XRole, 8>{}
                        : goExternRoles(*F, Text.substr(Bar + 1), A64);
    }
  }

  void set(DenseSet<Value *> &Set, Value *V) {
    if (Set.insert(V).second)
      Changed = true;
  }
  void set(DenseSet<const Argument *> &Set, const Argument *A) {
    if (Set.insert(A).second)
      Changed = true;
  }

  bool isLocal(Value *V) { return Local.count(V) != 0; }
  // Can a value of this type hold an address: a pointer, an integer of its
  // size, or what clang passes and returns small structs as ([2 x i64], i128,
  // { ptr, i64 })?
  bool holdsAddress(Type *T) {
    if (T->isPointerTy())
      return true;
    if (auto *IT = dyn_cast<IntegerType>(T))
      return IT->getBitWidth() >= DL.getPointerSizeInBits();
    if (isa<ArrayType>(T) || isa<VectorType>(T))
      return holdsAddress(T->getContainedType(0));
    if (auto *ST = dyn_cast<StructType>(T))
      return any_of(ST->elements(), [&](Type *E) { return holdsAddress(E); });
    return false;
  }

  // A pointer is stored into the memory at Addr: does it escape?
  bool storeEscapes(Value *Addr) {
    Value *B = baseOf(Addr);
    if (isLocal(B))
      return Dangerous.count(B) || Contents.count(B);
    return true;
  }
  // ... or is it returned from the local it is stored into?
  bool storeReturned(Value *Addr) {
    Value *B = baseOf(Addr);
    return isLocal(B) && RetContents.count(B);
  }
  bool storeSptr(Value *Addr) {
    Value *B = baseOf(Addr);
    return isLocal(B) && SptrContents.count(B);
  }
  // ... or does what it points to leak once it is read back?
  bool storeDeref(Value *Addr) {
    Value *B = baseOf(Addr);
    return !isLocal(B) || DerefContents.count(B);
  }

  struct Result {
    bool Addr = false;     // the root's value escapes
    bool Contents = false; // a pointer stored in the root's memory escapes
    bool Returned = false; // returned (CanReturn roots only)
    bool SptrContents = false; // a pointer read from the root goes to the sptr API
    bool RetContents = false; // a pointer stored in the root's memory is returned
    bool DerefContents = false; // ... has what it points to leaked
    bool VaList = false;   // used as a va_list
    bool ExplicitSptr = false;
    bool GoResult = false; // receives a struct of pointers from Go
  };

  // Is a value loaded from the root's memory leaked, or returned? Memoized
  // per round: the answer for a load does not depend on the root.
  struct LoadFate {
    bool Leak = false, Ret = false, Deref = false, Sptr = false;
  };
  DenseMap<Value *, LoadFate> LoadMemo;
  LoadFate loadEscapes(Value *L) {
    auto It = LoadMemo.find(L);
    if (It != LoadMemo.end())
      return It->second;
    LoadMemo[L] = {}; // cycles: optimistic within the round
    Result R = walk(L, L);
    // A leak a level further down counts as one at this level: the local
    // becomes dangerous, and so then does all stored into it. Dropped, it
    // lost x in std::format (x in p, &p in a lambda's capture, the lambda's
    // address in an -O0 spill slot; lit ShadowStack/09_deep_contents.c).
    LoadFate E{R.Addr, R.Returned, R.Contents || R.RetContents || R.DerefContents,
               R.ExplicitSptr || R.SptrContents};
    LoadMemo[L] = E;
    return E;
  }

  // Follow the values computed from Root and classify every use. A return
  // counts as an escape unless CanReturn (a formal, or a value loaded from a
  // local slot: the caller of walk decides what a return means for it).
  Result walk(Value *Root, Value *CanReturn) {
    Result R;
    SmallVector<Value *, 16> Work{Root};
    SmallPtrSet<Value *, 32> Seen{Root};
    auto push = [&](Value *V) {
      if (Seen.insert(V).second)
        Work.push_back(V);
    };
    while (!Work.empty()) {
      Value *V = Work.pop_back_val();
      for (Use &U : V->uses()) {
        auto *I = dyn_cast<Instruction>(U.getUser());
        if (!I) {
          R.Addr = true; // a constant expression user: give up
          continue;
        }
        // An address converted to an integer is followed like a pointer
        // (comparisons and hashing are common C); storing, passing or
        // returning the integer is what counts.
        if (isa<GetElementPtrInst>(I) || isa<BitCastInst>(I) ||
            isa<AddrSpaceCastInst>(I) || isa<PHINode>(I) || isa<SelectInst>(I) ||
            isa<FreezeInst>(I) || isa<InsertValueInst>(I) ||
            isa<ExtractValueInst>(I) || isa<PtrToIntInst>(I) ||
            isa<IntToPtrInst>(I) || isa<BinaryOperator>(I) || isa<CastInst>(I)) {
          if (isa<SelectInst>(I))
            if (U.getOperandNo() == 0)
              continue; // the condition
          push(I);
          continue;
        }
        if (isa<ICmpInst>(I) || isa<SwitchInst>(I))
          continue;
        if (auto *LI = dyn_cast<LoadInst>(I)) {
          // Reading through the pointer: the loaded value is the memory's
          // contents.
          if (holdsAddress(LI->getType())) {
            LoadFate Fate = loadEscapes(LI);
            R.Contents |= Fate.Leak;
            R.RetContents |= Fate.Ret;
            R.SptrContents |= Fate.Sptr;
            R.DerefContents |= Fate.Deref;
          }
          continue;
        }
        if (auto *SI = dyn_cast<StoreInst>(I)) {
          if (U.getOperandNo() == SI->getPointerOperandIndex())
            continue;
          if (storeEscapes(SI->getPointerOperand()))
            R.Addr = true;
          if (storeDeref(SI->getPointerOperand()))
            R.Contents = true;
          // sptr p = &x; goc_uptr_from_sptr(p): x is the API's too.
          if (storeSptr(SI->getPointerOperand()))
            R.ExplicitSptr = true;
          if (storeReturned(SI->getPointerOperand())) {
            if (CanReturn)
              R.Returned = true;
            else
              R.Addr = true;
          }
          continue;
        }
        if (isa<ReturnInst>(I)) {
          if (CanReturn)
            R.Returned = true;
          else
            R.Addr = true;
          continue;
        }
        if (auto *CX = dyn_cast<AtomicCmpXchgInst>(I)) {
          if (U.getOperandNo() != CX->getPointerOperandIndex())
            R.Addr = true;
          continue;
        }
        if (auto *RMW = dyn_cast<AtomicRMWInst>(I)) {
          if (U.getOperandNo() != RMW->getPointerOperandIndex())
            R.Addr = true;
          continue;
        }
        if (auto *CB = dyn_cast<CallBase>(I)) {
          call(*CB, U, R, push);
          continue;
        }
        // ptrtoint, inline-asm operands, anything else.
        R.Addr = true;
      }
    }
    return R;
  }

  // The root's memory is copied to Dst: its contents have the fate of what is
  // in Dst.
  void copied(Value *Dst, Result &R) {
    R.Contents |= storeEscapes(Dst);
    R.RetContents |= storeReturned(Dst);
    R.SptrContents |= storeSptr(Dst);
    R.DerefContents |= storeDeref(Dst);
  }

  template <typename Push>
  void call(CallBase &CB, Use &U, Result &R, Push push) {
    if (CB.isCallee(&U)) {
      R.Addr = true;
      return;
    }
    if (CB.isBundleOperand(&U)) {
      R.Addr = true;
      return;
    }
    unsigned ArgNo = CB.getArgOperandNo(&U);
    Function *F = CB.getCalledFunction();
    if (CB.isByValArgument(ArgNo)) {
      // The callee gets a copy: only the contents travel.
      const Argument *P = F && bodyDecides(*F, *CB.getFunction()) &&
                                  ArgNo < F->arg_size()
                              ? F->getArg(ArgNo)
                              : nullptr;
      // A pointer read from the copy and returned: we cannot follow it.
      auto *Copy = const_cast<Argument *>(P);
      if (!P || Contents.count(Copy) || RetContents.count(Copy) || DerefContents.count(Copy))
        R.Contents = true;
      return;
    }
    if (CB.isInlineAsm() || !F) {
      R.Addr = R.Contents = true;
      return;
    }
    switch (F->getIntrinsicID()) {
    case Intrinsic::not_intrinsic:
      break;
    case Intrinsic::lifetime_start:
    case Intrinsic::lifetime_end:
    case Intrinsic::var_annotation:
    case Intrinsic::annotation:
    case Intrinsic::dbg_declare:
    case Intrinsic::dbg_value:
    case Intrinsic::dbg_assign:
    case Intrinsic::invariant_start:
    case Intrinsic::invariant_end:
    case Intrinsic::prefetch:
    case Intrinsic::objectsize:
    case Intrinsic::assume:
      return;
    case Intrinsic::ptr_annotation:
    case Intrinsic::launder_invariant_group:
    case Intrinsic::strip_invariant_group:
      if (ArgNo == 0)
        push(&CB);
      return;
    case Intrinsic::memcpy:
    case Intrinsic::memcpy_inline:
    case Intrinsic::memmove:
      if (ArgNo == 1)
        copied(CB.getArgOperand(0), R);
      return;
    case Intrinsic::memset:
    case Intrinsic::memset_inline:
      return;
    case Intrinsic::vastart:
    case Intrinsic::vacopy:
    case Intrinsic::vaend:
      R.VaList = true;
      return;
    default:
      if (CB.doesNotCapture(ArgNo))
        return;
      R.Addr = R.Contents = true;
      return;
    }
    auto GX = GoExtern.find(F);
    if (GX != GoExtern.end()) {
      // Go may keep any pointer it is given; a struct copy and the result
      // buffer are the ABI's, not the program's.
      XRole Role = ArgNo < GX->second.size() ? GX->second[ArgNo] : XRole::Value;
      switch (Role) {
      case XRole::Sret:
        return;
      case XRole::SretGoPtrs:
        R.GoResult = true;
        return;
      case XRole::AggIndirect:
        R.Contents = true;
        return;
      case XRole::Value:
        R.Addr = R.Contents = true;
        return;
      }
    }
    StringRef N = F->getName();
    if (isUptrFromSptr(N) || isUptrAsSptr(N)) {
      R.ExplicitSptr = true;
      R.Addr = true;
      return;
    }
    if (isDynScopeCall(N) && ArgNo == (N == "goc_dynalloc" ? 1u : 0u)) {
      // The scope slot of the dynamic-alloca API.
      R.ExplicitSptr = true;
      return;
    }
    if (!bodyDecides(*F, *CB.getFunction())) {
      if (CB.paramHasAttr(ArgNo, Attribute::StructRet) && copiedResult(*F))
        return; // the callee writes its result there
      if (keepsPointerInRegisters(N)) {
        if (returnsDerived(N) && ArgNo == 0)
          push(&CB);
        // memcpy(dst, src, n) copies src's contents into dst.
        StringRef L = libcName(N);
        if ((L == "memcpy" || L == "memmove") && ArgNo == 1)
          copied(CB.getArgOperand(0), R);
        return;
      }
      R.Addr = R.Contents = true;
      return;
    }
    if (ArgNo >= F->arg_size()) { // a variadic actual of a C definition
      R.Addr = R.Contents = true;
      return;
    }
    const Argument *P = F->getArg(ArgNo);
    if (Captures.count(P))
      R.Addr = true;
    if (ArgContents.count(P))
      R.Contents = true;
    if (Returned.count(P))
      push(&CB);
  }

  // Values that may hold a Go pointer once stored into the alloca.
  bool holdsGoPointers(Value *Mem) {
    if (auto *AI = dyn_cast<AllocaInst>(Mem)) {
      auto It = S.SlotColor.find(AI);
      if (It != S.SlotColor.end() && It->second == Color::GPtr)
        return true;
      if (S.AdoptedGptrSlots.count(AI) || S.effective(AI) == Color::GPtr)
        return true;
      if (MDNode *MD = AI->getMetadata("goc.color"))
        if (auto *Str = dyn_cast<MDString>(MD->getOperand(0)))
          if (Str->getString() == "gptr")
            return true;
    }
    SmallVector<Value *, 8> Work{Mem};
    SmallPtrSet<Value *, 16> Seen{Mem};
    while (!Work.empty()) {
      Value *V = Work.pop_back_val();
      for (User *U : V->users()) {
        if (isa<GetElementPtrInst>(U) || isa<BitCastInst>(U) ||
            isa<AddrSpaceCastInst>(U)) {
          if (Seen.insert(U).second)
            Work.push_back(U);
          continue;
        }
        if (auto *II = dyn_cast<IntrinsicInst>(U))
          if (II->getIntrinsicID() == Intrinsic::ptr_annotation) {
            if (annotationString(II).contains("gptr"))
              return true;
            if (Seen.insert(U).second)
              Work.push_back(U);
            continue;
          }
        if (auto *SI = dyn_cast<StoreInst>(U)) {
          Value *Val = SI->getValueOperand();
          if (SI->getPointerOperand() == V && Val->getType()->isPointerTy()) {
            auto *PI = findInfo(S, Val);
            if (S.effective(Val) == Color::GPtr || (PI && PI->GoHeapProv))
              return true;
            // A Go-stack address from the explicit API must stay where the
            // stack maps see it. (Implicitly decoded words are not followed:
            // with the shadow stack on, only pinned locals still encode, see
            // shadow-stack.md §7.)
            if (auto *C = dyn_cast<CallBase>(Val->stripPointerCasts()))
              if (Function *F = C->getCalledFunction())
                if (isUptrAsSptr(F->getName()))
                  return true;
          }
          continue;
        }
        if (auto *MT = dyn_cast<MemTransferInst>(U))
          if (MT->getRawDest() == V && goHeapAddress(MT->getRawSource(), S))
            return true;
      }
    }
    return false;
  }

  void collect() {
    for (Function &F : M) {
      if (F.isDeclaration())
        continue;
      for (Instruction &I : F.getEntryBlock()) {
        auto *AI = dyn_cast<AllocaInst>(&I);
        if (!AI || !AI->isStaticAlloca())
          continue;
        TypeSize Size = DL.getTypeAllocSize(AI->getAllocatedType());
        if (Size.isScalable())
          continue;
        Local.insert(AI);
        if (AI->getMetadata("goc.dynscope")) {
          Pinned.insert(AI);
          PinWhy[AI] |= DynScope;
        }
        // Also a plain copy of one: AAPCS64 passes a va_list as a pointer to
        // the caller's copy, which no va_* intrinsic touches.
        if (isVaListType(AI->getAllocatedType())) {
          Pinned.insert(AI);
          PinWhy[AI] |= VaList;
        }
        if (holdsGoPointers(AI))
          GoHolders.insert(AI);
      }
      for (Argument &A : F.args())
        if (A.hasByValAttr()) {
          Local.insert(&A);
        } else if (A.hasStructRetAttr() && copiedResult(F)) {
          // The result buffer is a local of this function: clang builds the
          // returned variable right in it. What is stored in it goes to the
          // caller.
          Local.insert(&A);
          Contents.insert(&A);
          if (holdsGoPointers(&A))
            GoHolders.insert(&A);
        }
    }
    // A copy of a local that holds Go pointers holds them too (clang copies a
    // struct argument into a temporary before the call).
    bool Grew = true;
    while (Grew) {
      Grew = false;
      for (Function &F : M)
        for (Instruction &I : instructions(F)) {
          Value *Src = nullptr, *Dst = nullptr;
          if (auto *MT = dyn_cast<MemTransferInst>(&I)) {
            Src = MT->getRawSource();
            Dst = MT->getRawDest();
          } else if (auto *SI = dyn_cast<StoreInst>(&I)) {
            auto *LI = dyn_cast<LoadInst>(SI->getValueOperand());
            if (!LI || !LI->getType()->isAggregateType())
              continue;
            Src = LI->getPointerOperand();
            Dst = SI->getPointerOperand();
          } else {
            continue;
          }
          Value *To = baseOf(Dst);
          if (isPinnable(To) && Local.count(To) && GoHolders.count(baseOf(Src)) &&
              GoHolders.insert(To).second)
            Grew = true;
        }
    }
    for (Value *V : GoHolders) {
      Pinned.insert(V);
      PinWhy[V] |= GoPointers;
    }
  }

  void round() {
    LoadMemo.clear();
    for (Function &F : M) {
      if (F.isDeclaration())
        continue;
      for (Argument &A : F.args()) {
        if (!holdsAddress(A.getType()))
          continue;
        if (A.hasByValAttr() || (A.hasStructRetAttr() && copiedResult(F))) {
          // A byval formal is the callee's own copy, like an alloca. So is
          // the result buffer: if its address escapes, the function works on
          // a copy (CEShadow.cpp) and the caller's buffer is not captured.
          localRound(&A);
          continue;
        }
        Result R = walk(&A, &A);
        if (R.Addr)
          set(Captures, &A);
        // A pointer read out of *p and returned: the caller cannot follow it.
        if (R.Contents || R.RetContents || R.DerefContents)
          set(ArgContents, &A);
        if (R.Returned)
          set(Returned, &A);
      }
      for (Instruction &I : F.getEntryBlock()) {
        auto *AI = dyn_cast<AllocaInst>(&I);
        if (!AI || !Local.count(AI))
          continue;
        localRound(AI);
      }
    }
  }

  // Can stay on the Go stack for a reason of its own (a byval formal never
  // does).
  static bool isPinnable(Value *L) {
    auto *A = dyn_cast<Argument>(L);
    return isa<AllocaInst>(L) || (A && A->hasStructRetAttr());
  }

  void localRound(Value *L) {
    Result R = walk(L, nullptr);
    if (isPinnable(L)) {
      unsigned Why = (R.VaList ? VaList : 0) | (R.ExplicitSptr ? ExplicitSptr : 0) |
                     (R.GoResult ? GoResult : 0);
      if (Why) {
        PinWhy[L] |= Why;
        if (Pinned.insert(L).second)
          Changed = true;
      }
    }
    if (R.Addr || (!isPinnable(L) && (R.VaList || R.ExplicitSptr || R.GoResult)))
      set(Dangerous, L);
    if (R.Contents || Dangerous.count(L))
      set(Contents, L);
    if (R.RetContents)
      set(RetContents, L);
    if (R.SptrContents)
      set(SptrContents, L);
    if (R.DerefContents)
      set(DerefContents, L);
  }

  // Is V the address of a local in every case? Adds the locals to Out. Only
  // pointer variables are followed, and all that is stored into one counts.
  bool surelyLocal(Value *V, SmallPtrSetImpl<Value *> &Seen, SmallVectorImpl<Value *> &Out) {
    V = baseOf(V);
    if (!Seen.insert(V).second)
      return true; // a cycle adds nothing
    if (isLocal(V)) {
      auto *A = dyn_cast<Argument>(V);
      if (A && !A->hasByValAttr())
        return false; // the result buffer is the caller's
      Out.push_back(V);
      return true;
    }
    if (auto *Phi = dyn_cast<PHINode>(V))
      return all_of(Phi->incoming_values(), [&](Value *I) { return surelyLocal(I, Seen, Out); });
    if (auto *Sel = dyn_cast<SelectInst>(V))
      return surelyLocal(Sel->getTrueValue(), Seen, Out) &&
             surelyLocal(Sel->getFalseValue(), Seen, Out);
    auto *LI = dyn_cast<LoadInst>(V);
    auto *Var = LI ? dyn_cast<AllocaInst>(LI->getPointerOperand()) : nullptr;
    if (!Var || !Var->getAllocatedType()->isPointerTy())
      return false;
    bool Any = false;
    for (User *U : Var->users()) {
      if (isa<LoadInst>(U) || isa<DbgInfoIntrinsic>(U))
        continue;
      if (auto *II = dyn_cast<IntrinsicInst>(U))
        if (II->isLifetimeStartOrEnd())
          continue;
      auto *SI = dyn_cast<StoreInst>(U);
      if (!SI || SI->getPointerOperand() != Var || !surelyLocal(SI->getValueOperand(), Seen, Out))
        return false;
      Any = true;
    }
    return Any;
  }

  // The address of a local as the result: an error (CEShadow.cpp). walk() is
  // no basis for one. It says what may happen, and takes a struct for one
  // value: std::format returns the output iterator out of { end of the input,
  // output iterator }, and the input is a local array. Where it is only
  // possible, the local moves and the program is as wrong as it is elsewhere.
  void findReturned() {
    for (Function &F : M)
      for (BasicBlock &BB : F)
        if (auto *Ret = dyn_cast<ReturnInst>(BB.getTerminator()))
          if (Value *V = Ret->getReturnValue(); V && V->getType()->isPointerTy()) {
            SmallPtrSet<Value *, 8> Seen;
            SmallVector<Value *, 4> Out;
            if (surelyLocal(V, Seen, Out))
              ReturnedLocals.insert(Out.begin(), Out.end());
          }
  }

  void solve() {
    collect();
    unsigned Rounds = 0;
    do {
      Changed = false;
      round();
      ++Rounds;
    } while (Changed && Rounds < 1000);
    if (Changed)
      report_fatal_error("goc-shadow-stack: classification did not converge");
    findReturned();
  }

};

} // namespace

ShadowClasses classifyShadow(Module &M, ColorEscapeState &S) {
  Shadow SS(M, S);
  SS.solve();
  return std::move(static_cast<ShadowClasses &>(SS));
}

} // namespace goc::ce
