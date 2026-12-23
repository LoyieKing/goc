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

#include "llvm/IR/DebugInfo.h"
#include "llvm/IR/Dominators.h"
#include "llvm/Transforms/Utils/BasicBlockUtils.h"

namespace goc::sm {
bool fastStackAlloca();   // SMUptrInline.cpp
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
BasicBlock *sinkPoint(Function &F, ArrayRef<Value *> Frame) {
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
      BasicBlock *BB = I->getParent();
      if (auto *Phi = dyn_cast<PHINode>(I))
        BB = Phi->getIncomingBlock(U);
      if (!DT.isReachableFromEntry(BB))
        continue;
      At = At ? DT.findNearestCommonDominator(At, BB) : BB;
    }
  return At == &F.getEntryBlock() ? nullptr : At;
}

struct Lowering {
  Module &M;
  const DataLayout &DL;
  const ShadowClasses &SC;
  unsigned Sunk = 0;
  Lowering(Module &M, const ShadowClasses &SC) : M(M), DL(M.getDataLayout()), SC(SC) {}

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
      // Before the scope of F's VLAs, which the frame may join, is released.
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

  // Move F's dangerous locals into one frame from goc_dynalloc.
  bool lower(Function &F) {
    SmallVector<Value *, 8> Frame;
    for (Instruction &I : instructions(F))
      if (isa<InvokeInst>(I) || isa<ResumeInst>(I) || isa<CleanupReturnInst>(I) ||
          isa<CatchReturnInst>(I))
        return false; // no scope release on those exits; stay on the Go stack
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

    auto typeOf = [&](Value *V) -> Type * {
      if (auto *AI = dyn_cast<AllocaInst>(V))
        return AI->getAllocatedType();
      return cast<Argument>(V)->getParamByValType();
    };
    auto sizeOf = [&](Value *V) -> uint64_t {
      if (auto *AI = dyn_cast<AllocaInst>(V))
        return AI->getAllocationSize(DL)->getFixedValue();
      return DL.getTypeAllocSize(typeOf(V)).getFixedValue();
    };
    auto alignOf = [&](Value *V) -> uint64_t {
      if (auto *AI = dyn_cast<AllocaInst>(V))
        return AI->getAlign().value();
      auto *A = cast<Argument>(V);
      MaybeAlign MA = A->getParamAlign();
      return std::max<uint64_t>(MA ? MA->value() : 1,
                                DL.getABITypeAlign(typeOf(V)).value());
    };
    std::stable_sort(Frame.begin(), Frame.end(), [&](Value *A, Value *B) {
      return alignOf(A) > alignOf(B);
    });
    uint64_t Size = 0, MaxAlign = 16;
    SmallVector<uint64_t, 8> Offsets;
    for (Value *V : Frame) {
      uint64_t A = alignOf(V);
      MaxAlign = std::max(MaxAlign, A);
      Size = alignTo(Size, A);
      Offsets.push_back(Size);
      Size += std::max<uint64_t>(sizeOf(V), 1);
    }
    Size = alignTo(Size, 16);

    LLVMContext &C = M.getContext();
    Type *Ptr = PointerType::getUnqual(C);
    Type *I64 = Type::getInt64Ty(C);
    // goc_shadowalloc is goc_dynalloc's pool body under every
    // --fast-stack-alloca setting.
    FunctionCallee Allocate = M.getOrInsertFunction(
        "goc_shadowalloc", FunctionType::get(Ptr, {I64, Ptr}, false));
    FunctionCallee Release = M.getOrInsertFunction(
        "goc_shadowrelease", FunctionType::get(Type::getVoidTy(C), {Ptr}, false));

    // With the pool for VLAs too, the frame joins the function's
    // dynamic-alloca scope (lowerDynamicAllocas made one if F has VLAs, and
    // already releases it at every return): two scopes of one frame on one
    // pool would each see the other's header as a dead frame. Under
    // --no-fast-stack-alloca the VLAs live in the malloc table and the frame
    // takes a scope of its own in the pool's.
    AllocaInst *Head = nullptr;
    StoreInst *HeadInit = nullptr;
    if (goc::sm::fastStackAlloca())
      for (Instruction &I : F.getEntryBlock())
        if (auto *AI = dyn_cast<AllocaInst>(&I))
          if (AI->getMetadata("goc.dynscope")) {
            Head = AI;
            break;
          }
    BasicBlock &Entry = F.getEntryBlock();
    // Without VLAs on the same scope (whose save / restore regions could
    // cut the frame short), the frame need not be pushed at entry.
    BasicBlock *Sink = !Head && ShadowSink ? sinkPoint(F, Frame) : nullptr;
    if (Head) {
      for (User *U : Head->users())
        if (auto *SI = dyn_cast<StoreInst>(U))
          if (SI->getParent() == &Entry && isa<ConstantPointerNull>(SI->getValueOperand()))
            HeadInit = SI;
      if (!HeadInit)
        report_fatal_error("goc-shadow-stack: dynamic-alloca scope without its init");
    } else {
      IRBuilder<> B(&*Entry.getFirstInsertionPt());
      Head = B.CreateAlloca(Ptr, nullptr, "goc.shadow.head");
      Head->setMetadata("goc.dynscope", MDNode::get(C, {}));
      HeadInit = B.CreateStore(ConstantPointerNull::get(cast<PointerType>(Ptr)), Head);
      for (BasicBlock &BB : F)
        if (auto *RI = dyn_cast<ReturnInst>(BB.getTerminator())) {
          IRBuilder<> RB(RI);
          RB.CreateCall(Release, {Head});
        }
    }
    // The frame lives for the whole call: drop the locals' lifetime markers
    // (before choosing the insertion point, which may be one of them).
    for (Value *V : Frame)
      if (isa<AllocaInst>(V)) {
        SmallVector<Instruction *, 4> Dead;
        for (User *U : V->users())
          if (auto *II = dyn_cast<IntrinsicInst>(U))
            if (II->isLifetimeStartOrEnd())
              Dead.push_back(II);
        for (Instruction *I : Dead)
          I->eraseFromParent();
      }
    // After every entry alloca: goc-stackmap zeroes pointer slots right
    // after their allocas, and goc_shadowalloc is a call (a safepoint that may
    // grow the stack) at which the frame map already marks those slots.
    Instruction *After = HeadInit;
    for (Instruction &I : Entry)
      if (isa<AllocaInst>(I) && !I.comesBefore(After))
        After = &I;
    IRBuilder<> B(Sink ? &*Sink->getFirstInsertionPt() : After->getNextNode());
    uint64_t Ask = Size + (MaxAlign > 16 ? MaxAlign - 16 : 0);
    Value *Base;
    auto aligned = [&](IRBuilder<> &B, Value *Base) -> Value * {
      if (MaxAlign <= 16)
        return Base;
      Value *Pad = B.CreateAnd(B.CreateNeg(B.CreatePtrToInt(Base, I64)),
                               ConstantInt::get(I64, MaxAlign - 1));
      return B.CreateGEP(B.getInt8Ty(), Base, Pad, "goc.shadow.aligned");
    };
    // A by-value parameter is copied to its slot once per call, where the
    // frame is allocated: a sunk frame can be reached again.
    DenseMap<Value *, MemCpyInst *> Copies;
    auto copyParam = [&](IRBuilder<> &B, Argument *A, Value *Slot) {
      MaybeAlign Al(alignOf(A));
      return cast<MemCpyInst>(B.CreateMemCpy(Slot, Al, A, Al, sizeOf(A)));
    };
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
      Value *First = aligned(TB, New);
      for (unsigned i = 0; i < Frame.size(); ++i)
        if (auto *A = dyn_cast<Argument>(Frame[i]))
          Copies[A] = copyParam(
              TB, A, TB.CreateConstInBoundsGEP1_64(TB.getInt8Ty(), First, Offsets[i]));
      B.SetInsertPoint(IP);
      PHINode *Phi = B.CreatePHI(Ptr, 2, "goc.shadow.base");
      Phi->addIncoming(New, Then->getParent());
      Phi->addIncoming(Again, Test);
      Base = Phi;
    } else {
      Base = B.CreateCall(Allocate, {ConstantInt::get(I64, Ask), Head}, "goc.shadow");
    }
    // Debug declarations follow the slots they describe. An entry frame needs
    // this too: a record in front of the insertion point (the first local's, a
    // byval parameter's) would otherwise precede its slot.
    SmallVector<DbgDeclareInst *, 4> Declares;
    SmallVector<DbgVariableRecord *, 4> Records;
    for (Value *V : Frame) {
      for (DbgDeclareInst *D : findDbgDeclares(V))
        Declares.push_back(D);
      for (DbgVariableRecord *R : findDVRDeclares(V))
        Records.push_back(R);
    }
    Base = aligned(B, Base);
    SmallVector<Value *, 8> Slots;
    for (unsigned i = 0; i < Frame.size(); ++i) {
      Value *V = Frame[i];
      Value *Slot = B.CreateConstInBoundsGEP1_64(B.getInt8Ty(), Base, Offsets[i],
                                                 V->getName() + ".shadow");
      if (auto *AI = dyn_cast<AllocaInst>(V)) {
        AI->replaceAllUsesWith(Slot);
        AI->eraseFromParent();
      } else {
        auto *A = cast<Argument>(V);
        A->replaceAllUsesWith(Slot);
        if (Sink)
          Copies[A]->setSource(A);
        else
          copyParam(B, A, Slot);
      }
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
  Lowering L(M, SS);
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
    unsigned Before = 0;
    for (Instruction &I : F.getEntryBlock())
      if (auto *AI = dyn_cast<AllocaInst>(&I))
        Before += SS.Dangerous.count(AI) && !SS.Pinned.count(AI);
    for (Argument &A : F.args())
      Before += (A.hasByValAttr() || A.hasStructRetAttr()) &&
                SS.Dangerous.count(&A) && !SS.Pinned.count(&A);
    if (L.lower(F)) {
      Stats.Locals += Before;
      ++Stats.Functions;
    }
  }
  // Functions with a scope may be inlined into others with one: the pool
  // tells a scope inlined into the same machine frame from a dead callee's
  // by the frame's depth (frameDead in SMDynTable.cpp).
  for (Value *V : SS.Pinned)
    if (SS.Dangerous.count(V))
      ++Stats.PinnedEscaping;
  Stats.Sunk = L.Sunk;
  return Stats;
}

} // namespace goc::ce
