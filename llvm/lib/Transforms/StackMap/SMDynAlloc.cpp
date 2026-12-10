//===- SMDynAlloc.cpp - goc_dynalloc and friends ----------------------===//
//
// Bodies of the dynamic-alloca API (docs/design/runtime.md §5): a bump pool
// under --fast-stack-alloca, malloc/free otherwise. goc-uptr-inline
// (SMUptrInline.cpp) calls these through uptrHelperFor.

#include "Goc/Internal/StackMap.h"

using namespace llvm;

namespace goc::sm {

// Alloca pool: 16 MiB, one per process, bumped in-line. The pool lives in
// BSS, so it needs no init call and no allocator. Every module that bumps
// it defines it linkonce under the same goc.* name; the converter keeps
// goc.* data names verbatim (no package prefix) and DUPOK, so the Go linker
// keeps one copy for the whole program. JS_DEFAULT_STACK_SIZE is 1 MiB, but
// the goc CLI sets --stack-size 16384 KiB (EarleyBoyer and deep recursion
// exceed 1 MiB of nested frames), so the pool matches that limit and does
// not trap before QuickJS's own stack check.
//
// The pool is a shadow stack of the goroutine's C frames. A function's first
// allocation pushes a 16-byte header {previous top, depth} and the function
// keeps the header's address as its mark; returning pops back to it. depth
// is g.stack.hi minus the address of the function's scope slot: it grows
// with the call depth and does not change when the stack is copied. A Go
// panic (or Goexit) that discards C frames skips their pops, so their
// regions stay on the pool; the next first allocation at depth d pops every
// header with depth >= d first. Those frames cannot be live: a live frame
// is an ancestor of the current one, and lies strictly shallower. The
// garbage left over is bounded by the stack depth and does not grow from
// one panic to the next.
constexpr uint64_t DynPoolBytes = 16ULL << 20;
constexpr uint64_t DynHeader = 16;

static GlobalVariable *dynGlobal(Module &M, StringRef Name, Type *Ty, Constant *Init,
                                 uint64_t Alignment) {
  if (GlobalVariable *G = M.getGlobalVariable(Name, true))
    return G;
  auto *G = new GlobalVariable(M, Ty, false, GlobalValue::LinkOnceAnyLinkage, Init, Name);
  G->setVisibility(GlobalValue::HiddenVisibility);
  G->setAlignment(Align(Alignment));
  return G;
}

namespace {
// Where the bump state lives: the pool, its cursor (bytes used) and the end
// of the top header (0: no header).
struct Pool {
  Value *Base, *Off, *Top;
  Pool(Module &M) {
    LLVMContext &C = M.getContext();
    auto *I64 = Type::getInt64Ty(C);
    auto *Ty = ArrayType::get(Type::getInt8Ty(C), DynPoolBytes);
    Base = dynGlobal(M, "goc.alloca.pool", Ty, ConstantAggregateZero::get(Ty), 16);
    Off = dynGlobal(M, "goc.alloca.off", I64, ConstantInt::get(I64, 0), 8);
    Top = dynGlobal(M, "goc.alloca.top", I64, ConstantInt::get(I64, 0), 8);
  }
};
} // namespace

// Pop headers above NewOff (their frames are gone) and set the cursor.
static void dropTo(IRBuilder<> &B, Function *F, const Pool &P, Value *NewOff) {
  LLVMContext &C = F->getContext();
  auto *I64 = B.getInt64Ty();
  BasicBlock *Head = BasicBlock::Create(C, "drop.head", F);
  BasicBlock *Pop = BasicBlock::Create(C, "drop.pop", F);
  BasicBlock *Done = BasicBlock::Create(C, "drop.done", F);
  B.CreateStore(NewOff, P.Off);
  B.CreateBr(Head);
  B.SetInsertPoint(Head);
  Value *T = B.CreateLoad(I64, P.Top);
  B.CreateCondBr(B.CreateICmpUGT(T, NewOff), Pop, Done);
  B.SetInsertPoint(Pop);
  Value *H = B.CreateGEP(B.getInt8Ty(), P.Base, B.CreateSub(T, B.getInt64(DynHeader)));
  B.CreateStore(B.CreateLoad(I64, H), P.Top);
  B.CreateBr(Head);
  B.SetInsertPoint(Done);
}

// --fast-stack-alloca (goc-uptr-inline -goc-inline-dynalloc): pool bump, not a call.
Function *inlineDynAllocPool(Module &M) {
  LLVMContext &C = M.getContext();
  auto *I64 = Type::getInt64Ty(C);
  auto *I8 = Type::getInt8Ty(C);
  auto *Ptr = PointerType::getUnqual(C);
  auto *Null = ConstantPointerNull::get(Ptr);
  auto *FT = FunctionType::get(Ptr, {I64, Ptr}, false);
  Function *F = alwaysInlineUptr(M, "goc.inline.dynalloc", FT);
  if (!F->empty())
    return F;
  Pool P(M);
  BasicBlock *Entry = BasicBlock::Create(C, "entry", F);
  BasicBlock *Bad = BasicBlock::Create(C, "bad", F);
  BasicBlock *Check = BasicBlock::Create(C, "check", F);
  BasicBlock *First = BasicBlock::Create(C, "first", F);
  BasicBlock *Scan = BasicBlock::Create(C, "scan", F);
  BasicBlock *Dead = BasicBlock::Create(C, "dead", F);
  BasicBlock *Push = BasicBlock::Create(C, "push", F);
  BasicBlock *Bump = BasicBlock::Create(C, "bump", F);
  BasicBlock *Exhaust = BasicBlock::Create(C, "exhaust", F);
  BasicBlock *Ok = BasicBlock::Create(C, "ok", F);
  IRBuilder<> B(Entry);
  Value *Bytes = F->getArg(0);
  Value *Scope = F->getArg(1);
  Value *Overflow = B.CreateICmpUGT(Bytes, ConstantInt::get(I64, ~uint64_t{15}));
  B.CreateCondBr(B.CreateOr(B.CreateICmpEQ(Scope, Null), Overflow), Bad, Check);
  B.SetInsertPoint(Bad);
  emitUptrFatal(B, M, "dynamic alloca size overflow");

  // A pool address is never NULL: a set mark means this function already
  // pushed its header.
  B.SetInsertPoint(Check);
  Value *Aligned = B.CreateAnd(B.CreateAdd(Bytes, B.getInt64(15)), B.getInt64(~15));
  Value *Mark0 = B.CreateLoad(Ptr, Scope);
  B.CreateCondBr(B.CreateICmpEQ(Mark0, Null), First, Bump);

  B.SetInsertPoint(First);
  Value *Depth = B.CreateSub(tlsGWord(B, 8), B.CreatePtrToInt(Scope, I64));
  B.CreateBr(Scan);
  // Pop the headers of frames at this depth or deeper: they are dead.
  B.SetInsertPoint(Scan);
  Value *T = B.CreateLoad(I64, P.Top);
  Value *HOff = B.CreateSub(T, B.getInt64(DynHeader));
  Value *H = B.CreateGEP(I8, P.Base, HOff);
  BasicBlock *Probe = BasicBlock::Create(C, "probe", F, Dead);
  B.CreateCondBr(B.CreateICmpEQ(T, B.getInt64(0)), Push, Probe);
  B.SetInsertPoint(Probe);
  Value *HDepth = B.CreateLoad(I64, B.CreateGEP(I8, H, B.getInt64(8)));
  B.CreateCondBr(B.CreateICmpUGE(HDepth, Depth), Dead, Push);
  B.SetInsertPoint(Dead);
  B.CreateStore(HOff, P.Off);
  B.CreateStore(B.CreateLoad(I64, H), P.Top);
  B.CreateBr(Scan);

  B.SetInsertPoint(Push);
  Value *Cur0 = B.CreateLoad(I64, P.Off);
  Value *Need0 = B.CreateAdd(Aligned, B.getInt64(DynHeader));
  Value *Room0 = B.CreateICmpULE(Need0, B.CreateSub(B.getInt64(DynPoolBytes), Cur0));
  BasicBlock *Store = BasicBlock::Create(C, "store", F, Bump);
  B.CreateCondBr(Room0, Store, Exhaust);
  B.SetInsertPoint(Store);
  Value *NewH = B.CreateGEP(I8, P.Base, Cur0);
  B.CreateStore(B.CreateLoad(I64, P.Top), NewH);
  B.CreateStore(Depth, B.CreateGEP(I8, NewH, B.getInt64(8)));
  Value *Body0 = B.CreateAdd(Cur0, B.getInt64(DynHeader));
  B.CreateStore(Body0, P.Top);
  B.CreateStore(NewH, Scope);
  B.CreateStore(B.CreateAdd(Body0, Aligned), P.Off);
  B.CreateRet(B.CreateGEP(I8, P.Base, Body0));

  // Native alloca does not zero, and neither does the pool.
  B.SetInsertPoint(Bump);
  Value *Cur = B.CreateLoad(I64, P.Off);
  Value *Left = B.CreateSub(B.getInt64(DynPoolBytes), Cur);
  B.CreateCondBr(B.CreateICmpUGT(Aligned, Left), Exhaust, Ok);
  B.SetInsertPoint(Exhaust);
  emitUptrFatal(B, M, "alloca pool exhausted");
  B.SetInsertPoint(Ok);
  B.CreateStore(B.CreateAdd(Cur, Aligned), P.Off);
  B.CreateRet(B.CreateGEP(I8, P.Base, Cur));
  return F;
}

// The mark must lie in [pool, pool + off]: a corrupt scope traps.
static void checkMark(IRBuilder<> &B, Function *F, const Pool &P, Value *Mark) {
  LLVMContext &C = F->getContext();
  BasicBlock *Corrupt = BasicBlock::Create(C, "corrupt", F);
  BasicBlock *Ok = BasicBlock::Create(C, "mark.ok", F);
  Value *End = B.CreateGEP(B.getInt8Ty(), P.Base, B.CreateLoad(B.getInt64Ty(), P.Off));
  Value *In = B.CreateAnd(B.CreateICmpUGE(Mark, P.Base), B.CreateICmpULE(Mark, End));
  B.CreateCondBr(In, Ok, Corrupt);
  B.SetInsertPoint(Corrupt);
  emitUptrFatal(B, *F->getParent(), "alloca pool watermark corrupt");
  B.SetInsertPoint(Ok);
}

// A VLA mark only has to lie in the pool (see inlineDynRestorePool).
static void checkInPool(IRBuilder<> &B, Function *F, const Pool &P, Value *Mark) {
  LLVMContext &C = F->getContext();
  BasicBlock *Corrupt = BasicBlock::Create(C, "corrupt", F);
  BasicBlock *Ok = BasicBlock::Create(C, "mark.ok", F);
  Value *End = B.CreateGEP(B.getInt8Ty(), P.Base, B.getInt64(DynPoolBytes));
  Value *In = B.CreateAnd(B.CreateICmpUGE(Mark, P.Base), B.CreateICmpULE(Mark, End));
  B.CreateCondBr(In, Ok, Corrupt);
  B.SetInsertPoint(Corrupt);
  emitUptrFatal(B, *F->getParent(), "alloca pool watermark corrupt");
  B.SetInsertPoint(Ok);
}

static Value *offsetOf(IRBuilder<> &B, const Pool &P, Value *Addr) {
  return B.CreateSub(B.CreatePtrToInt(Addr, B.getInt64Ty()),
                     B.CreatePtrToInt(P.Base, B.getInt64Ty()));
}

Function *inlineDynReleasePool(Module &M) {
  LLVMContext &C = M.getContext();
  auto *I64 = Type::getInt64Ty(C);
  auto *Ptr = PointerType::getUnqual(C);
  auto *Null = ConstantPointerNull::get(Ptr);
  auto *FT = FunctionType::get(Type::getVoidTy(C), {Ptr}, false);
  Function *F = alwaysInlineUptr(M, "goc.inline.dynrelease", FT);
  if (!F->empty())
    return F;
  Pool P(M);
  BasicBlock *Entry = BasicBlock::Create(C, "entry", F);
  BasicBlock *Bad = BasicBlock::Create(C, "bad", F);
  BasicBlock *Empty = BasicBlock::Create(C, "empty", F);
  BasicBlock *Check = BasicBlock::Create(C, "check", F);
  BasicBlock *Done = BasicBlock::Create(C, "done", F);
  IRBuilder<> B(Entry);
  Value *Scope = F->getArg(0);
  B.CreateCondBr(B.CreateICmpEQ(Scope, Null), Bad, Empty);
  B.SetInsertPoint(Bad);
  emitUptrFatal(B, M, "missing dynamic alloca scope");
  B.SetInsertPoint(Empty);
  Value *Mark = B.CreateLoad(Ptr, Scope);
  B.CreateCondBr(B.CreateICmpEQ(Mark, Null), Done, Check);
  B.SetInsertPoint(Check);
  checkMark(B, F, P, Mark);
  // Everything above the header is this function's or a dead callee's.
  B.CreateStore(offsetOf(B, P, Mark), P.Off);
  B.CreateStore(B.CreateLoad(I64, Mark), P.Top);
  B.CreateStore(Null, Scope);
  B.CreateBr(Done);
  B.SetInsertPoint(Done);
  B.CreateRetVoid();
  return F;
}

// goc_dynsave / goc_dynrestore on the pool (a VLA's scope): the mark is the
// cursor's address; restoring it drops every byte bumped since, the
// function's own and (LIFO) nothing of a callee's. It never drops the
// function's own header, which may have been pushed after the save.
Function *inlineDynSavePool(Module &M) {
  LLVMContext &C = M.getContext();
  auto *I64 = Type::getInt64Ty(C);
  auto *Ptr = PointerType::getUnqual(C);
  auto *Null = ConstantPointerNull::get(Ptr);
  Function *F = alwaysInlineUptr(M, "goc.inline.dynsave", FunctionType::get(Ptr, {Ptr}, false));
  if (!F->empty())
    return F;
  Pool P(M);
  BasicBlock *Entry = BasicBlock::Create(C, "entry", F);
  BasicBlock *Bad = BasicBlock::Create(C, "bad", F);
  BasicBlock *Ok = BasicBlock::Create(C, "ok", F);
  IRBuilder<> B(Entry);
  B.CreateCondBr(B.CreateICmpEQ(F->getArg(0), Null), Bad, Ok);
  B.SetInsertPoint(Bad);
  emitUptrFatal(B, M, "missing dynamic alloca scope");
  B.SetInsertPoint(Ok);
  B.CreateRet(B.CreateGEP(B.getInt8Ty(), P.Base, B.CreateLoad(I64, P.Off)));
  return F;
}

Function *inlineDynRestorePool(Module &M) {
  LLVMContext &C = M.getContext();
  auto *Ptr = PointerType::getUnqual(C);
  auto *Null = ConstantPointerNull::get(Ptr);
  Function *F = alwaysInlineUptr(M, "goc.inline.dynrestore",
                                 FunctionType::get(Type::getVoidTy(C), {Ptr, Ptr}, false));
  if (!F->empty())
    return F;
  Pool P(M);
  BasicBlock *Entry = BasicBlock::Create(C, "entry", F);
  BasicBlock *Bad = BasicBlock::Create(C, "bad", F);
  BasicBlock *Check = BasicBlock::Create(C, "check", F);
  IRBuilder<> B(Entry);
  Value *Scope = F->getArg(0);
  Value *Mark = F->getArg(1);
  B.CreateCondBr(B.CreateICmpEQ(Scope, Null), Bad, Check);
  B.SetInsertPoint(Bad);
  emitUptrFatal(B, M, "missing dynamic alloca scope");
  B.SetInsertPoint(Check);
  checkInPool(B, F, P, Mark);
  // The mark may lie above the cursor: the first allocation after the save
  // (this function's own, or a callee's) can have taken back dead frames'
  // space below it. Nothing above the cursor is live, so keep the cursor.
  Value *Cur = B.CreateLoad(B.getInt64Ty(), P.Off);
  Value *MarkOff = offsetOf(B, P, Mark);
  Value *To = B.CreateSelect(B.CreateICmpULT(MarkOff, Cur), MarkOff, Cur);
  Value *Own = B.CreateLoad(Ptr, Scope);
  Value *OwnEnd = B.CreateAdd(offsetOf(B, P, Own), B.getInt64(DynHeader));
  Value *Keep = B.CreateAnd(B.CreateICmpNE(Own, Null), B.CreateICmpULT(To, OwnEnd));
  dropTo(B, F, P, B.CreateSelect(Keep, OwnEnd, To));
  B.CreateRetVoid();
  return F;
}

// --no-fast-stack-alloca: one malloc per alloca, chained on the scope and
// freed at return. Off the goroutine stack either way: Go pcsp cannot
// describe a mid-frame SP change, and the pointer must stay a cptr across
// stack growth. Block header: {previous, size}, 16 bytes, so the payload
// keeps malloc's 16-byte alignment.
Function *inlineDynAllocHeap(Module &M) {
  LLVMContext &C = M.getContext();
  auto *I64 = Type::getInt64Ty(C);
  auto *Ptr = PointerType::getUnqual(C);
  auto *Null = ConstantPointerNull::get(Ptr);
  auto *FT = FunctionType::get(Ptr, {I64, Ptr}, false);
  Function *F = alwaysInlineUptr(M, "goc.inline.dynalloc.heap", FT);
  if (!F->empty())
    return F;
  FunctionCallee Malloc = M.getOrInsertFunction("malloc", FunctionType::get(Ptr, {I64}, false));
  BasicBlock *Entry = BasicBlock::Create(C, "entry", F);
  BasicBlock *Bad = BasicBlock::Create(C, "bad", F);
  BasicBlock *Alloc = BasicBlock::Create(C, "alloc", F);
  BasicBlock *Oom = BasicBlock::Create(C, "oom", F);
  BasicBlock *Link = BasicBlock::Create(C, "link", F);
  IRBuilder<> B(Entry);
  Value *Bytes = F->getArg(0);
  Value *Scope = F->getArg(1);
  Value *Overflow = B.CreateICmpUGT(Bytes, ConstantInt::get(I64, ~uint64_t{15}));
  B.CreateCondBr(B.CreateOr(B.CreateICmpEQ(Scope, Null), Overflow), Bad, Alloc);
  B.SetInsertPoint(Bad);
  emitUptrFatal(B, M, "dynamic alloca size overflow");
  B.SetInsertPoint(Alloc);
  Value *Size = B.CreateAdd(Bytes, B.getInt64(16));
  Value *Block = B.CreateCall(Malloc, {Size});
  B.CreateCondBr(B.CreateICmpEQ(Block, Null), Oom, Link);
  B.SetInsertPoint(Oom);
  emitUptrFatal(B, M, "malloc failed for dynamic alloca");
  B.SetInsertPoint(Link);
  B.CreateStore(B.CreateLoad(Ptr, Scope), Block);
  B.CreateStore(Size, B.CreateGEP(B.getInt8Ty(), Block, B.getInt64(8)));
  B.CreateStore(Block, Scope);
  B.CreateRet(B.CreateGEP(B.getInt8Ty(), Block, B.getInt64(16)));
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
  FunctionCallee Free = M.getOrInsertFunction(
      "free", FunctionType::get(Type::getVoidTy(C), {Ptr}, false));
  BasicBlock *Entry = BasicBlock::Create(C, "entry", F);
  BasicBlock *Bad = BasicBlock::Create(C, "bad", F);
  BasicBlock *Start = BasicBlock::Create(C, "start", F);
  BasicBlock *Loop = BasicBlock::Create(C, "loop", F);
  BasicBlock *Body = BasicBlock::Create(C, "body", F);
  BasicBlock *Done = BasicBlock::Create(C, "done", F);
  IRBuilder<> B(Entry);
  Value *Scope = F->getArg(0);
  B.CreateCondBr(B.CreateICmpEQ(Scope, Null), Bad, Start);
  B.SetInsertPoint(Bad);
  emitUptrFatal(B, M, "missing dynamic alloca scope");
  B.SetInsertPoint(Start);
  Value *Head = B.CreateLoad(Ptr, Scope);
  B.CreateStore(Null, Scope);
  B.CreateBr(Loop);
  B.SetInsertPoint(Loop);
  PHINode *Cur = B.CreatePHI(Ptr, 2);
  Cur->addIncoming(Head, Start);
  B.CreateCondBr(B.CreateICmpEQ(Cur, Null), Done, Body);
  B.SetInsertPoint(Body);
  Value *Prev = B.CreateLoad(Ptr, Cur);
  B.CreateCall(Free, {Cur});
  Cur->addIncoming(Prev, Body);
  B.CreateBr(Loop);
  B.SetInsertPoint(Done);
  B.CreateRetVoid();
  return F;
}

// goc_dynsave / goc_dynrestore on the heap chain: the mark is the chain head;
// restoring it frees every block allocated since. A mark that is not on the
// chain is FATAL (the chain ends before it is found).
Function *inlineDynSaveHeap(Module &M) {
  LLVMContext &C = M.getContext();
  auto *Ptr = PointerType::getUnqual(C);
  auto *Null = ConstantPointerNull::get(Ptr);
  Function *F = alwaysInlineUptr(M, "goc.inline.dynsave.heap", FunctionType::get(Ptr, {Ptr}, false));
  if (!F->empty())
    return F;
  BasicBlock *Entry = BasicBlock::Create(C, "entry", F);
  BasicBlock *Bad = BasicBlock::Create(C, "bad", F);
  BasicBlock *Ok = BasicBlock::Create(C, "ok", F);
  IRBuilder<> B(Entry);
  B.CreateCondBr(B.CreateICmpEQ(F->getArg(0), Null), Bad, Ok);
  B.SetInsertPoint(Bad);
  emitUptrFatal(B, M, "missing dynamic alloca scope");
  B.SetInsertPoint(Ok);
  B.CreateRet(B.CreateLoad(Ptr, F->getArg(0)));
  return F;
}

Function *inlineDynRestoreHeap(Module &M) {
  LLVMContext &C = M.getContext();
  auto *Ptr = PointerType::getUnqual(C);
  auto *Null = ConstantPointerNull::get(Ptr);
  Function *F = alwaysInlineUptr(M, "goc.inline.dynrestore.heap",
                                 FunctionType::get(Type::getVoidTy(C), {Ptr, Ptr}, false));
  if (!F->empty())
    return F;
  FunctionCallee Free = M.getOrInsertFunction(
      "free", FunctionType::get(Type::getVoidTy(C), {Ptr}, false));
  BasicBlock *Entry = BasicBlock::Create(C, "entry", F);
  BasicBlock *Bad = BasicBlock::Create(C, "bad", F);
  BasicBlock *Start = BasicBlock::Create(C, "start", F);
  BasicBlock *Loop = BasicBlock::Create(C, "loop", F);
  BasicBlock *Next = BasicBlock::Create(C, "next", F);
  BasicBlock *Corrupt = BasicBlock::Create(C, "corrupt", F);
  BasicBlock *Body = BasicBlock::Create(C, "body", F);
  BasicBlock *Done = BasicBlock::Create(C, "done", F);
  IRBuilder<> B(Entry);
  Value *Scope = F->getArg(0);
  Value *Mark = F->getArg(1);
  B.CreateCondBr(B.CreateICmpEQ(Scope, Null), Bad, Start);
  B.SetInsertPoint(Bad);
  emitUptrFatal(B, M, "missing dynamic alloca scope");
  B.SetInsertPoint(Start);
  Value *Head = B.CreateLoad(Ptr, Scope);
  B.CreateBr(Loop);
  B.SetInsertPoint(Loop);
  PHINode *Cur = B.CreatePHI(Ptr, 2);
  Cur->addIncoming(Head, Start);
  B.CreateCondBr(B.CreateICmpEQ(Cur, Mark), Done, Next);
  B.SetInsertPoint(Next);
  B.CreateCondBr(B.CreateICmpEQ(Cur, Null), Corrupt, Body);
  B.SetInsertPoint(Corrupt);
  emitUptrFatal(B, M, "dynamic alloca mark not in scope");
  B.SetInsertPoint(Body);
  Value *Prev = B.CreateLoad(Ptr, Cur);
  B.CreateCall(Free, {Cur});
  Cur->addIncoming(Prev, Body);
  B.CreateBr(Loop);
  B.SetInsertPoint(Done);
  B.CreateStore(Mark, Scope);
  B.CreateRetVoid();
  return F;
}


} // namespace goc::sm
