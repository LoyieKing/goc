//===- SMDynHeap.cpp - goc_dynalloc and friends on malloc -------------===//
//
// --no-fast-stack-alloca (docs/design/runtime.md §5): one malloc per
// allocation. Off the goroutine stack either way: Go pcsp cannot describe
// a mid-frame SP change, and the pointer must stay a cptr across stack
// growth.
//
// The blocks of a goroutine form one chain, newest first, whose head is the
// top field of the goroutine's entry in goc.alloca.htab (SMDynTable.cpp).
// Each block starts with a 32-byte header {prev, depth, entry, mark}, so the
// payload keeps malloc's 16-byte alignment. A function's scope slot holds
// its oldest block (its mark); returning frees the chain down to and
// including it. A Go panic (or Goexit) that discards C frames skips their
// frees, so their blocks stay on the chain; a function's first allocation
// frees the blocks on top whose frames are gone (frameDead in
// SMDynTable.cpp), and a live ancestor that returns frees whatever is left
// above its own blocks. The goroutine gives
// the entry back when its chain becomes empty.

#include "SMDynTable.h"

using namespace llvm;

namespace goc::sm {

using namespace dyn;

static FunctionCallee mallocFn(Module &M) {
  auto *Ptr = PointerType::getUnqual(M.getContext());
  return M.getOrInsertFunction("malloc",
                               FunctionType::get(Ptr, {Type::getInt64Ty(M.getContext())}, false));
}
static FunctionCallee freeFn(Module &M) {
  auto *Ptr = PointerType::getUnqual(M.getContext());
  return M.getOrInsertFunction("free",
                               FunctionType::get(Type::getVoidTy(M.getContext()), {Ptr}, false));
}

static const char *CorruptMsg = "dynamic alloca scope corrupt";

// Free blocks from the top of E's chain until Stop(block) holds. Reaching
// the bottom (NULL) ends the walk if NullEnds, else the mark is not on the
// chain and it traps. The block it stopped at becomes the top.
template <typename StopFn>
static void freeDownTo(IRBuilder<> &B, Function *F, Value *E, bool NullEnds, StopFn Stop) {
  LLVMContext &C = F->getContext();
  Module &M = *F->getParent();
  auto *Ptr = B.getPtrTy();
  BasicBlock *Pre = B.GetInsertBlock();
  BasicBlock *Loop = BasicBlock::Create(C, "free.loop", F);
  BasicBlock *Test = BasicBlock::Create(C, "free.test", F);
  BasicBlock *Body = BasicBlock::Create(C, "free.body", F);
  BasicBlock *Done = BasicBlock::Create(C, "free.done", F);
  BasicBlock *AtNull = Done;
  if (!NullEnds)
    AtNull = BasicBlock::Create(C, "free.corrupt", F);
  Value *Top = B.CreateLoad(Ptr, field(B, E, ETop));
  B.CreateBr(Loop);
  B.SetInsertPoint(Loop);
  PHINode *Cur = B.CreatePHI(Ptr, 2, "cur");
  Cur->addIncoming(Top, Pre);
  B.CreateCondBr(B.CreateICmpEQ(Cur, ConstantPointerNull::get(Ptr)), AtNull, Test);
  if (!NullEnds) {
    B.SetInsertPoint(AtNull);
    emitUptrFatal(B, M, CorruptMsg);
  }
  B.SetInsertPoint(Test);
  B.CreateCondBr(Stop(B, Cur), Done, Body);
  B.SetInsertPoint(Body);
  Value *Prev = B.CreateLoad(Ptr, field(B, Cur, HPrev));
  B.CreateCall(freeFn(M), {Cur});
  Cur->addIncoming(Prev, Body);
  B.CreateBr(Loop);
  B.SetInsertPoint(Done);
  B.CreateStore(Cur, field(B, E, ETop));
}

static void checkScope(IRBuilder<> &B, Function *F, Value *Scope, BasicBlock *Ok) {
  Module &M = *F->getParent();
  BasicBlock *Bad = BasicBlock::Create(F->getContext(), "bad", F);
  B.CreateCondBr(B.CreateICmpEQ(Scope, ConstantPointerNull::get(B.getPtrTy())), Bad, Ok);
  B.SetInsertPoint(Bad);
  emitUptrFatal(B, M, "missing dynamic alloca scope");
}

Function *inlineDynAllocHeap(Module &M) {
  LLVMContext &C = M.getContext();
  auto *I64 = Type::getInt64Ty(C);
  auto *Ptr = PointerType::getUnqual(C);
  auto *Null = ConstantPointerNull::get(Ptr);
  auto *FT = FunctionType::get(Ptr, {I64, Ptr}, false);
  Function *F = alwaysInlineUptr(M, "goc.inline.dynalloc.heap", FT);
  if (!F->empty())
    return F;
  auto BB = [&](const char *N) { return BasicBlock::Create(C, N, F); };
  BasicBlock *Entry = BB("entry"), *Bad = BB("bad"), *Check = BB("check"), *First = BB("first"),
             *More = BB("more"), *Alloc = BB("alloc"), *Oom = BB("oom"), *Link = BB("link");
  IRBuilder<> B(Entry);
  Value *Bytes = F->getArg(0);
  Value *Scope = F->getArg(1);
  Value *Overflow = B.CreateICmpUGT(Bytes, ConstantInt::get(I64, ~uint64_t{63}));
  B.CreateCondBr(B.CreateOr(B.CreateICmpEQ(Scope, Null), Overflow), Bad, Check);
  B.SetInsertPoint(Bad);
  emitUptrFatal(B, M, "dynamic alloca size overflow");

  B.SetInsertPoint(Check);
  Value *Mark0 = B.CreateLoad(Ptr, Scope);
  B.CreateCondBr(B.CreateICmpEQ(Mark0, Null), First, More);

  // The function's first block: free the dead frames' blocks on top.
  B.SetInsertPoint(First);
  Value *E1 = ownEntry(B, M, Kind::Heap);
  Value *D1 = depthWord(B, scopeDepths(B, tlsGWord(B, 8), Scope));
  freeDownTo(B, F, E1, /*NullEnds=*/true, [&](IRBuilder<> &B, Value *Cur) {
    return B.CreateNot(frameDead(B, D1, Cur, loadField(B, Cur, HMark)));
  });
  BasicBlock *FirstEnd = B.GetInsertBlock();
  B.CreateBr(Alloc);

  B.SetInsertPoint(More);
  Value *E2 = B.CreateLoad(Ptr, field(B, Mark0, HEntry));
  Value *D2 = loadField(B, Mark0, HDepth);
  B.CreateBr(Alloc);

  B.SetInsertPoint(Alloc);
  PHINode *E = B.CreatePHI(Ptr, 2, "e");
  PHINode *D = B.CreatePHI(I64, 2, "depth");
  E->addIncoming(E1, FirstEnd);
  E->addIncoming(E2, More);
  D->addIncoming(D1, FirstEnd);
  D->addIncoming(D2, More);
  Value *Block = B.CreateCall(mallocFn(M), {B.CreateAdd(Bytes, B.getInt64(HeaderBytes))});
  B.CreateCondBr(B.CreateICmpEQ(Block, Null), Oom, Link);
  B.SetInsertPoint(Oom);
  emitUptrFatal(B, M, "malloc failed for dynamic alloca");

  B.SetInsertPoint(Link);
  B.CreateStore(B.CreateLoad(Ptr, field(B, E, ETop)), field(B, Block, HPrev));
  storeField(B, Block, HDepth, D);
  B.CreateStore(E, field(B, Block, HEntry));
  Value *Mark = B.CreateSelect(B.CreateICmpEQ(Mark0, Null), Block, Mark0);
  B.CreateStore(Mark, field(B, Block, HMark));
  B.CreateStore(Block, field(B, E, ETop));
  B.CreateStore(Mark, Scope);
  B.CreateRet(B.CreateConstInBoundsGEP1_64(B.getInt8Ty(), Block, HeaderBytes));
  return F;
}

Function *inlineDynReleaseHeap(Module &M) {
  LLVMContext &C = M.getContext();
  auto *Ptr = PointerType::getUnqual(C);
  auto *Null = ConstantPointerNull::get(Ptr);
  auto *FT = FunctionType::get(Type::getVoidTy(C), {Ptr}, false);
  Function *F = alwaysInlineUptr(M, "goc.inline.dynrelease.heap", FT);
  if (!F->empty())
    return F;
  auto BB = [&](const char *N) { return BasicBlock::Create(C, N, F); };
  BasicBlock *Entry = BB("entry"), *Start = BB("start"), *Have = BB("have"),
             *GiveBack = BB("giveback"), *Done = BB("done");
  IRBuilder<> B(Entry);
  Value *Scope = F->getArg(0);
  checkScope(B, F, Scope, Start);
  B.SetInsertPoint(Start);
  Value *Mark = B.CreateLoad(Ptr, Scope);
  B.CreateCondBr(B.CreateICmpEQ(Mark, Null), Done, Have);
  // Everything above the mark is a dead callee's; then the mark itself.
  B.SetInsertPoint(Have);
  Value *E = headerEntry(B, F, Mark, CorruptMsg);
  freeDownTo(B, F, E, /*NullEnds=*/false,
             [&](IRBuilder<> &B, Value *Cur) { return B.CreateICmpEQ(Cur, Mark); });
  Value *Prev = B.CreateLoad(Ptr, field(B, Mark, HPrev));
  B.CreateCall(freeFn(M), {Mark});
  B.CreateStore(Prev, field(B, E, ETop));
  B.CreateStore(Null, Scope);
  B.CreateCondBr(B.CreateICmpEQ(Prev, Null), GiveBack, Done);
  // The outermost frame that allocated: the chain is empty, give it back.
  B.SetInsertPoint(GiveBack);
  releaseEntry(B, E);
  B.CreateBr(Done);
  B.SetInsertPoint(Done);
  B.CreateRetVoid();
  return F;
}

// goc_dynsave / goc_dynrestore on the chain (a VLA's scope): the mark is the
// chain's top; restoring it frees every block allocated since, never the
// function's own first block, which may have been allocated after the save.
// Save allocates that block (0 bytes) first if the function has none, so
// both find the goroutine's chain through it. The mark may be gone from the
// chain (a dead callee's block that a later first allocation freed); then
// the walk stops at the function's own block, and everything above that is
// the function's since the save or dead.
Function *inlineDynSaveHeap(Module &M) {
  LLVMContext &C = M.getContext();
  auto *Ptr = PointerType::getUnqual(C);
  auto *Null = ConstantPointerNull::get(Ptr);
  Function *F = alwaysInlineUptr(M, "goc.inline.dynsave.heap", FunctionType::get(Ptr, {Ptr}, false));
  if (!F->empty())
    return F;
  auto BB = [&](const char *N) { return BasicBlock::Create(C, N, F); };
  BasicBlock *Entry = BB("entry"), *Ok = BB("ok"), *Push = BB("push"), *Have = BB("have");
  IRBuilder<> B(Entry);
  Value *Scope = F->getArg(0);
  checkScope(B, F, Scope, Ok);
  B.SetInsertPoint(Ok);
  B.CreateCondBr(B.CreateICmpEQ(B.CreateLoad(Ptr, Scope), Null), Push, Have);
  B.SetInsertPoint(Push);
  B.CreateCall(inlineDynAllocHeap(M), {B.getInt64(0), Scope});
  B.CreateBr(Have);
  B.SetInsertPoint(Have);
  Value *E = B.CreateLoad(Ptr, field(B, B.CreateLoad(Ptr, Scope), HEntry));
  B.CreateRet(B.CreateLoad(Ptr, field(B, E, ETop)));
  return F;
}

Function *inlineDynRestoreHeap(Module &M) {
  LLVMContext &C = M.getContext();
  auto *Ptr = PointerType::getUnqual(C);
  Function *F = alwaysInlineUptr(M, "goc.inline.dynrestore.heap",
                                 FunctionType::get(Type::getVoidTy(C), {Ptr, Ptr}, false));
  if (!F->empty())
    return F;
  BasicBlock *Entry = BasicBlock::Create(C, "entry", F);
  BasicBlock *Start = BasicBlock::Create(C, "start", F);
  IRBuilder<> B(Entry);
  Value *Scope = F->getArg(0);
  Value *Mark = F->getArg(1);
  checkScope(B, F, Scope, Start);
  B.SetInsertPoint(Start);
  Value *Own = B.CreateLoad(Ptr, Scope);
  Value *E = headerEntry(B, F, Own, CorruptMsg);
  freeDownTo(B, F, E, /*NullEnds=*/false, [&](IRBuilder<> &B, Value *Cur) {
    return B.CreateOr(B.CreateICmpEQ(Cur, Mark), B.CreateICmpEQ(Cur, Own));
  });
  B.CreateRetVoid();
  return F;
}

} // namespace goc::sm
