//===- SMDynAlloc.cpp - goc_dynalloc and friends ----------------------===//
//
// Bodies of the dynamic-alloca API (docs/design/runtime.md §5): a bump pool
// per goroutine under --fast-stack-alloca; SMDynHeap.cpp has the malloc
// bodies. goc-uptr-inline (SMUptrInline.cpp) calls these through
// uptrHelperFor.

#include "SMDynTable.h"

using namespace llvm;

namespace goc::sm {

// A pool is a shadow stack of the goroutine's C frames (SMDynTable.cpp has the
// table that finds it). A function's first allocation pushes a 32-byte header
// {previous top, depth, entry, itself} and the function keeps the header's
// address as its mark; returning pops back to it. A Go panic (or Goexit) that
// discards C frames skips their pops, so their regions stay on the pool and
// the goroutine keeps the entry; the next first allocation pops the headers on
// top whose frames are gone (frameDead in SMDynTable.cpp): every one at its
// own depth or deeper, and shallower ones whose scope slot no longer holds
// them. What is left over is bounded by the stack depth and does not grow from
// one panic to the next. The pool grows in segments (SMDynSeg.cpp) up to
// -goc-shadow-stack-max; addresses in it (cursor, tops, marks) are absolute.
using namespace dyn;
constexpr uint64_t DynHeader = HeaderBytes;
// Larger requests are a size computation gone wrong (and would overflow the
// bounds arithmetic below).
constexpr uint64_t MaxRequest = 1ULL << 48;

static Value *ownEntry(IRBuilder<> &B, Module &M) { return dyn::ownEntry(B, M, Kind::Pool); }

// A scope's first pool allocation starts this far past its header (the
// header is the scope's mark): goc-color-escape finds a shadow frame again
// from its scope (CEShadow.cpp).
uint64_t poolHeaderBytes() { return DynHeader; }
static Value *ptrAt(IRBuilder<> &B, Value *Addr) { return B.CreateIntToPtr(Addr, B.getPtrTy()); }
static Value *addrOf(IRBuilder<> &B, Value *P) { return B.CreatePtrToInt(P, B.getInt64Ty()); }

// Pop the headers of the current segment that lie at or above the cursor
// (their frames are gone); the cursor is already set.
static void dropAboveCursor(IRBuilder<> &B, Function *F, Value *E) {
  LLVMContext &C = F->getContext();
  BasicBlock *Head = BasicBlock::Create(C, "drop.head", F);
  BasicBlock *Test = BasicBlock::Create(C, "drop.test", F);
  BasicBlock *Pop = BasicBlock::Create(C, "drop.pop", F);
  BasicBlock *Done = BasicBlock::Create(C, "drop.done", F);
  B.CreateBr(Head);
  B.SetInsertPoint(Head);
  Value *T = loadField(B, E, ETop);
  B.CreateCondBr(B.CreateICmpUGT(T, loadField(B, E, ECur)), Test, Done);
  B.SetInsertPoint(Test);
  Value *H = B.CreateSub(T, B.getInt64(DynHeader));
  B.CreateCondBr(inCurrentSegment(B, E, H), Pop, Done);
  B.SetInsertPoint(Pop);
  storeField(B, E, ETop, loadField(B, ptrAt(B, H), HPrev));
  B.CreateBr(Head);
  B.SetInsertPoint(Done);
}

// --fast-stack-alloca (goc-uptr-inline -goc-inline-dynalloc): pool bump, not a call.
Function *inlineDynAllocPool(Module &M) {
  LLVMContext &C = M.getContext();
  auto *I64 = Type::getInt64Ty(C);
  auto *Ptr = PointerType::getUnqual(C);
  auto *Null = ConstantPointerNull::get(Ptr);
  auto *FT = FunctionType::get(Ptr, {I64, Ptr}, false);
  Function *F = alwaysInlineUptr(M, "goc.inline.dynalloc", FT);
  if (!F->empty())
    return F;
  auto BB = [&](const char *N) { return BasicBlock::Create(C, N, F); };
  BasicBlock *Entry = BB("entry"), *Bad = BB("bad"), *Check = BB("check"), *First = BB("first"),
             *Scan = BB("scan"), *Probe = BB("probe"), *Dead = BB("dead"), *Push = BB("push"),
             *GrowP = BB("push.grow"), *Store = BB("store"), *Bump = BB("bump"),
             *GrowB = BB("bump.grow"), *Ok = BB("ok");
  IRBuilder<> B(Entry);
  Value *Bytes = F->getArg(0);
  Value *Scope = F->getArg(1);
  Value *Overflow = B.CreateICmpUGT(Bytes, B.getInt64(MaxRequest));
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
  Value *E = ownEntry(B, M);
  Value *Depth = scopeDepth(B, Scope);
  B.CreateBr(Scan);
  // Pop the headers of dead frames (frameDead).
  B.SetInsertPoint(Scan);
  Value *T = loadField(B, E, ETop);
  Value *H = ptrAt(B, B.CreateSub(T, B.getInt64(DynHeader)));
  B.CreateCondBr(B.CreateICmpEQ(T, B.getInt64(0)), Push, Probe);
  B.SetInsertPoint(Probe);
  B.CreateCondBr(frameDead(B, Scope, Depth, H), Dead, Push);
  B.SetInsertPoint(Dead);
  setCursor(B, E, H);
  storeField(B, E, ETop, loadField(B, H, HPrev));
  B.CreateBr(Scan);

  B.SetInsertPoint(Push);
  Value *Cur0 = loadField(B, E, ECur);
  Value *Need0 = B.CreateAdd(Aligned, B.getInt64(DynHeader));
  Value *Room0 = B.CreateICmpULE(Need0, B.CreateSub(loadField(B, E, EEnd), Cur0));
  B.CreateCondBr(Room0, Store, GrowP);
  B.SetInsertPoint(GrowP);
  Value *Cur1 = addrOf(B, growPool(B, E, Need0));
  B.CreateBr(Store);
  B.SetInsertPoint(Store);
  PHINode *At = B.CreatePHI(I64, 2, "at");
  At->addIncoming(Cur0, Push);
  At->addIncoming(Cur1, GrowP);
  Value *NewH = ptrAt(B, At);
  storeField(B, NewH, HPrev, loadField(B, E, ETop));
  storeField(B, NewH, HDepth, Depth);
  B.CreateStore(E, field(B, NewH, HEntry));
  B.CreateStore(NewH, field(B, NewH, HMark));
  Value *Body0 = B.CreateAdd(At, B.getInt64(DynHeader));
  storeField(B, E, ETop, Body0);
  B.CreateStore(NewH, Scope);
  storeField(B, E, ECur, B.CreateAdd(Body0, Aligned));
  B.CreateRet(ptrAt(B, Body0));

  // Native alloca does not zero, and neither does the pool.
  B.SetInsertPoint(Bump);
  Value *EB = B.CreateLoad(Ptr, field(B, Mark0, HEntry));
  Value *Cur = loadField(B, EB, ECur);
  Value *Left = B.CreateSub(loadField(B, EB, EEnd), Cur);
  B.CreateCondBr(B.CreateICmpUGT(Aligned, Left), GrowB, Ok);
  B.SetInsertPoint(GrowB);
  Value *Cur2 = addrOf(B, growPool(B, EB, Aligned));
  B.CreateBr(Ok);
  B.SetInsertPoint(Ok);
  PHINode *AtB = B.CreatePHI(I64, 2, "at");
  AtB->addIncoming(Cur, Bump);
  AtB->addIncoming(Cur2, GrowB);
  storeField(B, EB, ECur, B.CreateAdd(AtB, Aligned));
  B.CreateRet(ptrAt(B, AtB));
  return F;
}

// A mark is a header of the calling goroutine's pool, which records itself:
// a corrupt scope traps. Returns the entry.
static Value *checkMark(IRBuilder<> &B, Function *F, Value *Mark) {
  LLVMContext &C = F->getContext();
  Module &M = *F->getParent();
  const char *Msg = "alloca pool watermark corrupt";
  Value *E = headerEntry(B, F, Mark, Msg);
  BasicBlock *Corrupt = BasicBlock::Create(C, "corrupt", F);
  BasicBlock *Ok = BasicBlock::Create(C, "mark.ok", F);
  Value *Self = B.CreateLoad(B.getPtrTy(), field(B, Mark, HMark));
  B.CreateCondBr(B.CreateICmpEQ(Self, Mark), Ok, Corrupt);
  B.SetInsertPoint(Corrupt);
  emitUptrFatal(B, M, Msg);
  B.SetInsertPoint(Ok);
  return E;
}

Function *inlineDynReleasePool(Module &M) {
  LLVMContext &C = M.getContext();
  auto *Ptr = PointerType::getUnqual(C);
  auto *Null = ConstantPointerNull::get(Ptr);
  auto *FT = FunctionType::get(Type::getVoidTy(C), {Ptr}, false);
  Function *F = alwaysInlineUptr(M, "goc.inline.dynrelease", FT);
  if (!F->empty())
    return F;
  BasicBlock *Entry = BasicBlock::Create(C, "entry", F);
  BasicBlock *Bad = BasicBlock::Create(C, "bad", F);
  BasicBlock *Empty = BasicBlock::Create(C, "empty", F);
  BasicBlock *Check = BasicBlock::Create(C, "check", F);
  BasicBlock *GiveBack = BasicBlock::Create(C, "giveback", F);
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
  Value *E = checkMark(B, F, Mark);
  // Everything above the header is this function's or a dead callee's.
  setCursor(B, E, Mark);
  Value *Prev = loadField(B, Mark, HPrev);
  storeField(B, E, ETop, Prev);
  B.CreateStore(Null, Scope);
  B.CreateCondBr(B.CreateICmpEQ(Prev, B.getInt64(0)), GiveBack, Done);
  // The outermost frame that allocated: the pool is empty, give it back.
  B.SetInsertPoint(GiveBack);
  trimPool(B, E);
  releaseEntry(B, E);
  B.CreateBr(Done);
  B.SetInsertPoint(Done);
  B.CreateRetVoid();
  return F;
}

// goc_dynsave / goc_dynrestore on the pool (a VLA's scope): the mark is the
// cursor; restoring it drops every byte bumped since, the function's own and
// (LIFO) nothing of a callee's. It never drops the function's own header,
// which may have been pushed after the save. Save pushes the header first if
// the function has none, so both find the goroutine's pool through it.
Function *inlineDynSavePool(Module &M) {
  LLVMContext &C = M.getContext();
  auto *Ptr = PointerType::getUnqual(C);
  auto *Null = ConstantPointerNull::get(Ptr);
  Function *F = alwaysInlineUptr(M, "goc.inline.dynsave", FunctionType::get(Ptr, {Ptr}, false));
  if (!F->empty())
    return F;
  BasicBlock *Entry = BasicBlock::Create(C, "entry", F);
  BasicBlock *Bad = BasicBlock::Create(C, "bad", F);
  BasicBlock *Ok = BasicBlock::Create(C, "ok", F);
  BasicBlock *Push = BasicBlock::Create(C, "push", F);
  BasicBlock *Have = BasicBlock::Create(C, "have", F);
  IRBuilder<> B(Entry);
  Value *Scope = F->getArg(0);
  B.CreateCondBr(B.CreateICmpEQ(Scope, Null), Bad, Ok);
  B.SetInsertPoint(Bad);
  emitUptrFatal(B, M, "missing dynamic alloca scope");
  B.SetInsertPoint(Ok);
  B.CreateCondBr(B.CreateICmpEQ(B.CreateLoad(Ptr, Scope), Null), Push, Have);
  B.SetInsertPoint(Push);
  B.CreateCall(inlineDynAllocPool(M), {B.getInt64(0), Scope});
  B.CreateBr(Have);
  B.SetInsertPoint(Have);
  Value *E = B.CreateLoad(Ptr, field(B, B.CreateLoad(Ptr, Scope), HEntry));
  B.CreateRet(ptrAt(B, loadField(B, E, ECur)));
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
  auto BB = [&](const char *N) { return BasicBlock::Create(C, N, F); };
  BasicBlock *Entry = BB("entry"), *Bad = BB("bad"), *Check = BB("check"), *Here = BB("here"),
             *Older = BB("older"), *Drop = BB("drop");
  IRBuilder<> B(Entry);
  Value *Scope = F->getArg(0);
  Value *Mark = addrOf(B, F->getArg(1));
  B.CreateCondBr(B.CreateICmpEQ(Scope, Null), Bad, Check);
  B.SetInsertPoint(Bad);
  emitUptrFatal(B, M, "missing dynamic alloca scope");
  // The function's own header (pushed by the save at the latest) names the
  // pool.
  B.SetInsertPoint(Check);
  Value *Own = B.CreateLoad(Ptr, Scope);
  Value *E = checkMark(B, F, Own);
  B.CreateCondBr(inCurrentSegment(B, E, Mark), Here, Older);
  // The mark may lie above the cursor: the first allocation after the save
  // (a callee's) can have taken back dead frames' space below it. Nothing
  // above the cursor is live, so keep the cursor. Nor go below the
  // function's own header.
  B.SetInsertPoint(Here);
  Value *Cur = loadField(B, E, ECur);
  Value *To = B.CreateBinaryIntrinsic(Intrinsic::umin, Mark, Cur);
  Value *OwnEnd = B.CreateAdd(addrOf(B, Own), B.getInt64(DynHeader));
  Value *Keep = B.CreateAnd(inCurrentSegment(B, E, Own), B.CreateICmpULT(To, OwnEnd));
  storeField(B, E, ECur, B.CreateSelect(Keep, OwnEnd, To));
  B.CreateBr(Drop);
  // In an older segment: the allocations since the save took new segments,
  // pop them. In none of the chain: it lay in a segment already popped,
  // above the cursor, so nothing changes.
  B.SetInsertPoint(Older);
  unwindTo(B, E, Mark);
  B.CreateBr(Drop);
  B.SetInsertPoint(Drop);
  dropAboveCursor(B, F, E);
  B.CreateRetVoid();
  return F;
}

} // namespace goc::sm
