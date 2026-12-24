//===- CEShadow.cpp - dangerous C locals move to the shadow stack ----===//
//
// docs/design/shadow-stack.md. A static alloca whose
// address may outlive what the Go stack copier can see (stored to memory that
// is not a tracked local, returned, converted to an integer, passed to Go or
// to a callee that may capture it) is moved off the goroutine stack: the
// function's dangerous allocas become one frame allocated with goc_dynalloc
// (the per-goroutine pool of runtime.md §5) and released at every return. The
// address of a shadow local is a plain cptr: it does not move when the stack
// is copied, so it may be kept in the heap and used from any goroutine while
// its frame lives.
//
// The classification is a monotone fixpoint over the module:
//   Dangerous(a)   alloca a's address escapes
//   Contents(a)    a pointer stored into a may escape (read back and leaked,
//                  copied out, or a itself is dangerous)
//   Captures(p)    formal p's value may escape (the callee keeps it)
//   ArgContents(p) a pointer stored in *p may escape through the callee
//   Returned(p)    the callee may return a value derived from p
// A store of a value into a local slot b is an escape of the value exactly
// when Dangerous(b) or Contents(b): clang -O0 keeps every pointer variable in
// an alloca, and treating those stores as escapes would condemn every local
// whose address is ever taken.
//
// Some allocas must stay on the Go stack ("pinned"): the dynamic-alloca scope
// slot (its depth is its offset from g.stack.hi), allocas that hold Go
// pointers (the collector does not scan the shadow stack), va_lists (they
// point at the frame's own argument area), and allocas given to the explicit
// sptr API. A pinned alloca whose address escapes is a compile error (§9),
// except under the explicit sptr API (deprecated), which encodes it itself;
// everything stored into a pinned alloca is treated as escaping.
//
// This runs right after goc-color-escape's first color analysis, which tells
// which slots hold Go pointers; the colors are then worked out again on the
// moved IR (GocColorEscape.cpp).

#include "CEShadow.h"
#include "Goc/ColorEscape.h"

#include "llvm/IR/DebugInfo.h"
#include "llvm/IR/Dominators.h"
#include "llvm/Transforms/Utils/BasicBlockUtils.h"

namespace goc::sm {
bool fastStackAlloca();     // SMUptrInline.cpp
uint64_t poolHeaderBytes(); // SMDynAlloc.cpp
}

namespace goc::ce {

static cl::opt<bool> ShadowSink(
    "goc-shadow-sink", cl::init(true),
    cl::desc("allocate a shadow frame where its locals are first needed, not at entry"));

static cl::opt<bool> ShadowDebug(
    "goc-shadow-debug", cl::init(false),
    cl::desc("print the shadow-stack classification of every local"));

namespace {

// Where a function's shadow frame is allocated when it has a scope of its
// own: the nearest block that dominates every use of the frame's locals. A
// call that never gets there pushes nothing (goc_shadowrelease then finds no
// mark). The block may run more than once per call (a loop); the frame is
// allocated the first time and found again from the scope after that.
// Null: the entry block.
// Copies is where by-value parameters are copied in: they move to the frame's
// allocation.
BasicBlock *sinkPoint(Function &F, ArrayRef<Value *> Frame,
                      const SmallPtrSetImpl<Instruction *> &Copies) {
  DominatorTree DT(F);
  BasicBlock *At = nullptr;
  for (Value *V : Frame)
    for (Use &U : V->uses()) {
      auto *I = dyn_cast<Instruction>(U.getUser());
      if (!I)
        return nullptr;
      if (auto *II = dyn_cast<IntrinsicInst>(I))
        if (II->isLifetimeStartOrEnd())
          continue;
      if (Copies.count(I))
        continue;
      BasicBlock *BB = I->getParent();
      if (auto *Phi = dyn_cast<PHINode>(I))
        BB = Phi->getIncomingBlock(U);
      if (!DT.isReachableFromEntry(BB))
        continue;
      At = At ? DT.findNearestCommonDominator(At, BB) : BB;
    }
  return At == &F.getEntryBlock() ? nullptr : At;
}

// The frame's place and size for locals of these types and alignments.
struct Layout {
  SmallVector<uint64_t, 8> Offsets;
  uint64_t Size = 0, MaxAlign = 16;
};

bool hasExceptionEdges(Function &F) {
  for (Instruction &I : instructions(F))
    if (isa<InvokeInst>(I) || isa<ResumeInst>(I) || isa<CleanupReturnInst>(I) ||
        isa<CatchReturnInst>(I))
      return true; // no scope release on those exits
  return false;
}

// In goc-color-escape: a local that moves becomes a call of goc.shadow.local
// for the colors to be worked out on (a cptr, like the frame's slot it will
// be), and at the end an alloca again, marked !goc.shadow. Moving it waits
// for On: a local whose address escapes only to a callee that gets inlined
// is then a register again (a carry passed to a function pointer that
// resolves, llvm-libc's multiword arithmetic), and the locals of the callees
// inlined into a function share its one frame.
struct Deferral {
  Module &M;
  const DataLayout &DL;
  const ShadowClasses &SC;
  Deferral(Module &M, const ShadowClasses &SC) : M(M), DL(M.getDataLayout()), SC(SC) {}

  // F's result buffer is the caller's memory, usually on the Go stack. When
  // F lets its address escape, F works on a local instead (which then moves
  // to the shadow stack) and copies it out at every return.
  AllocaInst *localResult(Function &F) {
    Argument *Ret = nullptr;
    for (Argument &A : F.args())
      if (A.hasStructRetAttr() && SC.Dangerous.count(&A) && !SC.Pinned.count(&A))
        Ret = &A;
    if (!Ret)
      return nullptr;
    Type *Ty = Ret->getParamStructRetType();
    IRBuilder<> B(&*F.getEntryBlock().getFirstInsertionPt());
    AllocaInst *Tmp = B.CreateAlloca(Ty, nullptr, Ret->getName() + ".local");
    MaybeAlign MA = Ret->getParamAlign();
    Align Al = std::max(MA ? *MA : Align(1), DL.getABITypeAlign(Ty));
    Tmp->setAlignment(Al);
    Ret->replaceAllUsesWith(Tmp);
    for (BasicBlock &BB : F) {
      auto *RI = dyn_cast<ReturnInst>(BB.getTerminator());
      if (!RI)
        continue;
      // Before the scope of F's VLAs is released.
      Instruction *At = RI;
      for (Instruction &I : BB)
        if (auto *CI = dyn_cast<CallInst>(&I))
          if (Function *Callee = CI->getCalledFunction())
            if (Callee->getName() == "goc_dynrelease") {
              At = CI;
              break;
            }
      IRBuilder<> RB(At);
      RB.CreateMemCpy(Ret, Al, Tmp, Al, DL.getTypeAllocSize(Ty).getFixedValue());
    }
    return Tmp;
  }

  // F's dangerous locals, by-value parameters and result buffer; false if
  // none moves.
  bool defer(Function &F, SmallVectorImpl<DeferredLocal> &Out) {
    if (hasExceptionEdges(F))
      return false; // stay on the Go stack
    SmallVector<Value *, 8> Frame;
    for (Instruction &I : F.getEntryBlock())
      if (auto *AI = dyn_cast<AllocaInst>(&I))
        if (SC.Dangerous.count(AI) && !SC.Pinned.count(AI))
          Frame.push_back(AI);
    for (Argument &A : F.args())
      if (A.hasByValAttr() && SC.Dangerous.count(&A))
        Frame.push_back(&A);
    // Last: a new alloca may sit where an erased one of SC's sets was.
    if (AllocaInst *Tmp = localResult(F))
      Frame.push_back(Tmp);
    if (Frame.empty())
      return false;
    LLVMContext &C = M.getContext();
    FunctionCallee Local = M.getOrInsertFunction(
        "goc.shadow.local", FunctionType::get(PointerType::getUnqual(C), false));
    // The frame lives for the whole call: drop the lifetime markers before
    // choosing where the slots go, which may be one of them (the entry block
    // of musl's getgrent begins with the lifetime.start of a moving local).
    for (Value *V : Frame)
      if (auto *AI = dyn_cast<AllocaInst>(V)) {
        SmallVector<Instruction *, 4> Dead;
        for (User *U : AI->users())
          if (auto *II = dyn_cast<IntrinsicInst>(U))
            if (II->isLifetimeStartOrEnd())
              Dead.push_back(II);
        for (Instruction *I : Dead)
          I->eraseFromParent();
      }
    BasicBlock &Entry = F.getEntryBlock();
    Instruction *After = nullptr;
    for (Instruction &I : Entry)
      if (isa<AllocaInst>(I))
        After = &I;
    IRBuilder<> B(After ? After->getNextNode() : &*Entry.getFirstInsertionPt());
    SmallVector<DbgDeclareInst *, 4> Declares;
    SmallVector<DbgVariableRecord *, 4> Records;
    for (Value *V : Frame) {
      for (DbgDeclareInst *D : findDbgDeclares(V))
        Declares.push_back(D);
      for (DbgVariableRecord *R : findDVRDeclares(V))
        Records.push_back(R);
    }
    Instruction *Last = nullptr;
    for (Value *V : Frame) {
      CallInst *Slot = B.CreateCall(Local, {}, V->getName());
      Last = Slot;
      if (auto *AI = dyn_cast<AllocaInst>(V)) {
        Out.push_back({Slot, AI->getAllocatedType(), AI->getAlign()});
        AI->replaceAllUsesWith(Slot);
        AI->eraseFromParent();
        continue;
      }
      // A by-value parameter is copied into its slot.
      auto *A = cast<Argument>(V);
      Type *Ty = A->getParamByValType();
      MaybeAlign MA = A->getParamAlign();
      Align Al = std::max(MA ? *MA : Align(1), DL.getABITypeAlign(Ty));
      Out.push_back({Slot, Ty, Al});
      A->replaceAllUsesWith(Slot);
      Last = cast<Instruction>(
          B.CreateMemCpy(Slot, Al, A, Al, DL.getTypeAllocSize(Ty).getFixedValue()));
      Last->setMetadata("goc.shadow.copy", MDNode::get(C, {}));
    }
    // Debug declarations follow the slots they describe.
    for (DbgDeclareInst *D : Declares)
      D->moveAfter(Last);
    for (DbgVariableRecord *R : Records) {
      R->removeFromParent();
      Last->getParent()->insertDbgRecordAfter(R, Last);
    }
    return true;
  }
};

// Base rounded up to MaxAlign (the pool gives 16).
Value *aligned(IRBuilder<> &B, Value *Base, uint64_t MaxAlign) {
  if (MaxAlign <= 16)
    return Base;
  Value *Pad = B.CreateAnd(B.CreateNeg(B.CreatePtrToInt(Base, B.getInt64Ty())),
                           B.getInt64(MaxAlign - 1));
  return B.CreateGEP(B.getInt8Ty(), Base, Pad, "goc.shadow.aligned");
}

// goc-shadow-frames: F's locals marked !goc.shadow move into one frame from
// the pool.
struct Lowering {
  Module &M;
  const DataLayout &DL;
  unsigned Sunk = 0;
  Lowering(Module &M) : M(M), DL(M.getDataLayout()) {}

  bool lower(Function &F, SmallVectorImpl<AllocaInst *> &Locals) {
    if (hasExceptionEdges(F))
      return false;
    std::stable_sort(Locals.begin(), Locals.end(), [&](AllocaInst *A, AllocaInst *B) {
      return A->getAlign() > B->getAlign();
    });
    Layout L;
    for (AllocaInst *AI : Locals) {
      uint64_t A = AI->getAlign().value();
      L.MaxAlign = std::max(L.MaxAlign, A);
      L.Size = alignTo(L.Size, A);
      L.Offsets.push_back(L.Size);
      L.Size += std::max<uint64_t>(AI->getAllocationSize(DL)->getFixedValue(), 1);
    }
    L.Size = alignTo(L.Size, 16);
    SmallVector<Value *, 8> Frame(Locals.begin(), Locals.end());

    LLVMContext &C = M.getContext();
    Type *Ptr = PointerType::getUnqual(C);
    Type *I64 = Type::getInt64Ty(C);
    // goc_shadowalloc is goc_dynalloc's pool body under every
    // --fast-stack-alloca setting.
    FunctionCallee Allocate = M.getOrInsertFunction(
        "goc_shadowalloc", FunctionType::get(Ptr, {I64, Ptr}, false));
    FunctionCallee Release = M.getOrInsertFunction(
        "goc_shadowrelease", FunctionType::get(Type::getVoidTy(C), {Ptr}, false));

    // The frame has a scope of its own. After inlining, F may hold the
    // scopes of several functions' VLAs, each released where its function
    // ended; two scopes in one machine frame are told apart by the pool
    // (frameDead in SMDynTable.cpp). A VLA's save / restore region could cut
    // a frame pushed inside it short, so with VLAs the frame is pushed at
    // entry, below them all.
    bool HasVLAs = false;
    for (Instruction &I : instructions(F))
      if (auto *AI = dyn_cast<AllocaInst>(&I))
        HasVLAs |= AI->getMetadata("goc.dynscope") != nullptr;
    HasVLAs &= goc::sm::fastStackAlloca();
    // The copies of by-value parameters, still at entry and from them.
    SmallPtrSet<Instruction *, 4> Copies;
    for (AllocaInst *AI : Locals)
      for (User *U : AI->users())
        if (auto *MC = dyn_cast<MemCpyInst>(U))
          if (MC->getMetadata("goc.shadow.copy") && MC->getRawDest() == AI &&
              isa<Argument>(MC->getRawSource()) && MC->getParent() == &F.getEntryBlock())
            Copies.insert(MC);
    BasicBlock &Entry = F.getEntryBlock();
    // The static allocas first: On may have put other code between them,
    // and the frame is allocated right after them.
    Instruction *FirstCode = nullptr;
    for (Instruction &I : make_early_inc_range(Entry)) {
      auto *AI = dyn_cast<AllocaInst>(&I);
      if (!AI || !AI->isStaticAlloca()) {
        if (!FirstCode && !isa<PHINode>(I))
          FirstCode = &I;
        continue;
      }
      if (FirstCode)
        AI->moveBefore(FirstCode);
    }
    BasicBlock *Sink = !HasVLAs && ShadowSink ? sinkPoint(F, Frame, Copies) : nullptr;
    AllocaInst *Head = new AllocaInst(Ptr, DL.getAllocaAddrSpace(), nullptr, Align(8),
                                      "goc.shadow.head", Entry.getFirstInsertionPt());
    Head->setMetadata("goc.dynscope", MDNode::get(C, {}));
    IRBuilder<> HB(FirstCode);
    StoreInst *HeadInit = HB.CreateStore(ConstantPointerNull::get(cast<PointerType>(Ptr)), Head);
    for (BasicBlock &BB : F)
      if (auto *RI = dyn_cast<ReturnInst>(BB.getTerminator())) {
        IRBuilder<> RB(RI);
        RB.CreateCall(Release, {Head});
      }
    // The frame lives for the whole call: drop the locals' lifetime markers
    // (before choosing the insertion point, which may be one of them).
    for (AllocaInst *AI : Locals) {
      SmallVector<Instruction *, 4> Dead;
      for (User *U : AI->users())
        if (auto *II = dyn_cast<IntrinsicInst>(U))
          if (II->isLifetimeStartOrEnd())
            Dead.push_back(II);
      for (Instruction *I : Dead)
        I->eraseFromParent();
    }
    // After every entry alloca (HeadInit is): goc-stackmap zeroes pointer
    // slots right after their allocas, and goc_shadowalloc is a call (a
    // safepoint that may grow the stack) at which the frame map already marks
    // those slots.
    IRBuilder<> B(Sink ? &*Sink->getFirstInsertionPt() : HeadInit->getNextNode());
    uint64_t Ask = L.Size + (L.MaxAlign > 16 ? L.MaxAlign - 16 : 0);
    Value *Base;
    if (Sink) {
      // The scope is the frame's alone: once it holds a mark, the frame
      // starts right after that header.
      Instruction *IP = &*B.GetInsertPoint();
      Value *Mark = B.CreateLoad(Ptr, Head, "goc.shadow.mark");
      Value *Fresh = B.CreateICmpEQ(Mark, ConstantPointerNull::get(cast<PointerType>(Ptr)));
      Value *Again = B.CreateConstInBoundsGEP1_64(B.getInt8Ty(), Mark,
                                                  goc::sm::poolHeaderBytes());
      BasicBlock *Test = IP->getParent();
      Instruction *Then = SplitBlockAndInsertIfThen(Fresh, IP, false);
      IRBuilder<> TB(Then);
      Value *New = TB.CreateCall(Allocate, {ConstantInt::get(I64, Ask), Head}, "goc.shadow");
      // By-value parameters are copied in once per call, where the frame is
      // allocated: a sunk frame can be reached again.
      Value *First = aligned(TB, New, L.MaxAlign);
      for (unsigned i = 0; i < Locals.size(); ++i)
        for (User *U : make_early_inc_range(Locals[i]->users()))
          if (auto *MC = dyn_cast<MemCpyInst>(U); MC && Copies.count(MC)) {
            MC->setDest(TB.CreateConstInBoundsGEP1_64(TB.getInt8Ty(), First, L.Offsets[i]));
            MC->moveBefore(Then);
          }
      B.SetInsertPoint(IP);
      PHINode *Phi = B.CreatePHI(Ptr, 2, "goc.shadow.base");
      Phi->addIncoming(New, Then->getParent());
      Phi->addIncoming(Again, Test);
      Base = Phi;
    } else {
      Base = B.CreateCall(Allocate, {ConstantInt::get(I64, Ask), Head}, "goc.shadow");
    }
    // Debug declarations follow the slots they describe. An entry frame needs
    // this too: a record in front of the insertion point would otherwise
    // precede its slot.
    SmallVector<DbgDeclareInst *, 4> Declares;
    SmallVector<DbgVariableRecord *, 4> Records;
    for (Value *V : Frame) {
      for (DbgDeclareInst *D : findDbgDeclares(V))
        Declares.push_back(D);
      for (DbgVariableRecord *R : findDVRDeclares(V))
        Records.push_back(R);
    }
    Base = aligned(B, Base, L.MaxAlign);
    SmallVector<Value *, 8> Slots;
    for (unsigned i = 0; i < Locals.size(); ++i) {
      AllocaInst *AI = Locals[i];
      Value *Slot = B.CreateConstInBoundsGEP1_64(B.getInt8Ty(), Base, L.Offsets[i],
                                                 AI->getName() + ".shadow");
      AI->replaceAllUsesWith(Slot);
      AI->eraseFromParent();
      Slots.push_back(Slot);
    }
    if (auto *Last = dyn_cast<Instruction>(Slots.back())) {
      for (DbgDeclareInst *D : Declares)
        D->moveAfter(Last);
      for (DbgVariableRecord *R : Records) {
        R->removeFromParent();
        Last->getParent()->insertDbgRecordAfter(R, Last);
      }
    }
    if (Sink)
      ++Sunk;
    retag(F, Slots);
    return true;
  }

  // Values computed from shadow slots are cptr: drop the stack colors the
  // color pass gave them, so goc-stackmap neither spills them as stack roots
  // nor maps the words they are stored into as stack pointers (a copy of such
  // a word to C memory is an error there). Followed through GEPs, casts,
  // phis and selects, and through a pointer variable's slot when every store
  // into the slot stores a shadow pointer (clang -O0 keeps p = &x in one).
  void retag(Function &F, ArrayRef<Value *> Slots) {
    DenseSet<Value *> D(Slots.begin(), Slots.end());
    auto in = [&](Value *V) {
      return D.count(V) || isa<ConstantPointerNull>(V) || isa<UndefValue>(V);
    };
    // A slot only loaded and stored to, and the values stored into it.
    DenseMap<AllocaInst *, SmallVector<Value *, 4>> Stored;
    DenseSet<AllocaInst *> Opaque;
    for (Instruction &I : F.getEntryBlock())
      if (auto *AI = dyn_cast<AllocaInst>(&I)) {
        if (!AI->getAllocatedType()->isPointerTy())
          continue;
        auto &Vals = Stored[AI];
        for (Use &U : AI->uses()) {
          auto *SI = dyn_cast<StoreInst>(U.getUser());
          if (SI && U.getOperandNo() == SI->getPointerOperandIndex()) {
            Vals.push_back(SI->getValueOperand());
            continue;
          }
          auto *LI = dyn_cast<LoadInst>(U.getUser());
          if (!LI || !LI->getType()->isPointerTy())
            Opaque.insert(AI);
        }
      }
    bool Grew = true;
    while (Grew) {
      Grew = false;
      for (Instruction &I : instructions(F)) {
        if (D.count(&I) || !I.getType()->isPointerTy())
          continue;
        bool Is = false;
        if (isa<GetElementPtrInst>(I) || isa<BitCastInst>(I) || isa<AddrSpaceCastInst>(I))
          Is = D.count(I.getOperand(0)) != 0;
        else if (auto *Phi = dyn_cast<PHINode>(&I))
          Is = all_of(Phi->incoming_values(), in) &&
               any_of(Phi->incoming_values(), [&](Value *V) { return D.count(V); });
        else if (auto *Sel = dyn_cast<SelectInst>(&I))
          Is = in(Sel->getTrueValue()) && in(Sel->getFalseValue()) &&
               (D.count(Sel->getTrueValue()) || D.count(Sel->getFalseValue()));
        else if (auto *LI = dyn_cast<LoadInst>(&I)) {
          auto *AI = dyn_cast<AllocaInst>(LI->getPointerOperand());
          auto It = AI ? Stored.find(AI) : Stored.end();
          Is = It != Stored.end() && !Opaque.count(AI) && !It->second.empty() &&
               all_of(It->second, in) &&
               any_of(It->second, [&](Value *V) { return D.count(V); });
        }
        if (Is) {
          D.insert(&I);
          Grew = true;
        }
      }
    }
    MDNode *CPtr = MDNode::get(M.getContext(), MDString::get(M.getContext(), "cptr"));
    for (Value *V : D)
      if (auto *I = dyn_cast<Instruction>(V)) {
        if (MDNode *MD = I->getMetadata("goc.color"))
          if (auto *Str = dyn_cast<MDString>(MD->getOperand(0)))
            if (Str->getString() == "sptr")
              I->setMetadata("goc.color", CPtr);
        I->setMetadata("goc.prov", nullptr);
      }
  }
};

// "'name' (file:line)" for a diagnostic about local V.
std::string describeLocal(Value *V) {
  DILocalVariable *Var = nullptr;
  for (DbgDeclareInst *D : findDbgDeclares(V))
    Var = D->getVariable();
  for (DbgVariableRecord *R : findDVRDeclares(V))
    Var = R->getVariable();
  if (auto *A = dyn_cast<Argument>(V))
    if (!Var)
      return ("parameter " + Twine(A->getArgNo() + 1)).str();
  if (!Var)
    return V->getName().empty() ? "(unnamed)" : ("'" + V->getName() + "'").str();
  return ("'" + Var->getName() + "' (" + Var->getFilename() + ":" +
          Twine(Var->getLine()) + ")")
      .str();
}

// §9: a pinned local cannot move to the shadow stack, and without the uptr
// path its escaping address would be a raw Go stack address in the heap. A
// va_list is the exception: it escapes by being passed to a v-function on the
// same goroutine, which an argument register or stack slot carries.
void rejectPinnedEscapes(Module &M, ColorEscapeState &S, ShadowClasses &SS) {
  // A frame ends when its function returns, wherever it lives: the address
  // of a local is never a valid result (C: a dangling pointer).
  for (Value *V : SS.ReturnedLocals) {
    Instruction *At = dyn_cast<Instruction>(V);
    if (auto *A = dyn_cast<Argument>(V))
      At = &*A->getParent()->getEntryBlock().getFirstInsertionPt();
    S.error(At, "address of local " + describeLocal(V) +
                    " is returned: its frame ends when the function returns");
  }
  auto check = [&](Value *L, Instruction *At) {
    if (!SS.Pinned.count(L) || !SS.Dangerous.count(L))
      return;
    unsigned Why = SS.PinWhy.lookup(L);
    std::string What = describeLocal(L);
    if (Why & ShadowClasses::GoPointers)
      S.error(At, "address of local " + What +
                      " escapes, but it holds Go pointers: the shadow stack "
                      "is not scanned by the GC; allocate it on the heap");
    else if (Why & ShadowClasses::GoResult)
      S.error(At, "address of local " + What +
                      " escapes, but it receives pointers from a Go call; "
                      "copy the result to another local first");
  };
  for (Function &F : M) {
    if (F.isDeclaration())
      continue;
    for (Argument &A : F.args())
      if (A.hasStructRetAttr())
        check(&A, &*F.getEntryBlock().getFirstInsertionPt());
    for (Instruction &I : F.getEntryBlock())
      if (isa<AllocaInst>(I))
        check(&I, &I);
  }
}

} // namespace

ShadowStats promoteShadowAllocas(Module &M, ColorEscapeState &S) {
  ShadowStats Stats;
  ShadowClasses SS = classifyShadow(M, S);
  rejectPinnedEscapes(M, S, SS);
  Deferral D(M, SS);
  if (ShadowDebug)
    for (Function &F : M)
      for (Instruction &I : instructions(F))
        if (auto *AI = dyn_cast<AllocaInst>(&I))
          if (SS.Local.count(AI))
            errs() << "goc-shadow: " << F.getName() << ": " << *AI
                   << (SS.Dangerous.count(AI) ? " dangerous" : "")
                   << (SS.Contents.count(AI) ? " contents" : "")
                   << (SS.Pinned.count(AI) ? " pinned" : "") << "\n";
  for (Function &F : M) {
    if (F.isDeclaration())
      continue;
    size_t Before = Stats.Deferred.size();
    if (D.defer(F, Stats.Deferred)) {
      Stats.Locals += Stats.Deferred.size() - Before;
      ++Stats.Functions;
    }
  }
  for (Value *V : SS.Pinned)
    if (SS.Dangerous.count(V))
      ++Stats.PinnedEscaping;
  return Stats;
}

void restoreShadowLocals(Module &M, ArrayRef<DeferredLocal> Deferred) {
  LLVMContext &C = M.getContext();
  MDNode *Mark = MDNode::get(C, {});
  for (const DeferredLocal &D : Deferred) {
    // In its place, right after the entry block's other allocas: the frame
    // keeps their order.
    auto *AI = new AllocaInst(D.Ty, M.getDataLayout().getAllocaAddrSpace(), nullptr, D.Al, "",
                              D.Slot->getIterator());
    AI->takeName(D.Slot);
    AI->setMetadata("goc.shadow", Mark);
    D.Slot->replaceAllUsesWith(AI);
    D.Slot->eraseFromParent();
  }
  if (Function *Local = M.getFunction("goc.shadow.local"))
    if (Local->use_empty())
      Local->eraseFromParent();
}

} // namespace goc::ce

bool goc::runShadowFrames(llvm::Module &M) {
  using namespace llvm;
  using namespace goc::ce;
  Lowering L(M);
  unsigned Frames = 0, Locals = 0;
  for (Function &F : M) {
    if (F.isDeclaration())
      continue;
    SmallVector<AllocaInst *, 8> Marked;
    for (Instruction &I : instructions(F))
      if (auto *AI = dyn_cast<AllocaInst>(&I))
        if (AI->getMetadata("goc.shadow"))
          Marked.push_back(AI);
    if (Marked.empty())
      continue;
    unsigned N = Marked.size();
    if (L.lower(F, Marked)) {
      ++Frames;
      Locals += N;
    } else {
      for (AllocaInst *AI : Marked)
        AI->setMetadata("goc.shadow", nullptr);
    }
  }
  errs() << "goc-shadow-frames: summary: " << Locals << " local(s) in " << Frames
         << " frame(s), sunk frames=" << L.Sunk << " in module '" << M.getModuleIdentifier()
         << "'\n";
  return Frames != 0;
}
