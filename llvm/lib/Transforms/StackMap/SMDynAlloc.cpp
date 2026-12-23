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
// {previous top, depth, entry, unused} and the function keeps the header's
// address as its mark; returning pops back to it. A Go panic (or Goexit) that
// discards C frames skips their pops, so their regions stay on the pool and
// the goroutine keeps the entry; the next first allocation pops the headers on
// top whose frames are gone (frameDead in SMDynTable.cpp): every one at its
// own depth or deeper, and shallower ones whose scope slot no longer holds
// them. What is left over is bounded by the stack depth and does not grow from
// one panic to the next. The pool grows in segments (SMDynSeg.cpp) up to
// -goc-shadow-stack-max; addresses in it (cursor, tops, marks) are absolute.
//
// Every call of a function with a shadow frame pushes and pops one, so the
// inline code is only the usual case: the goroutine owns its home slot (or
// left it empty and nobody took it since), the top header is live, the
// current segment has room and never overflowed. Anything else goes to
// one cold call that does the whole push (goc.alloca.push) or pop
// (goc.alloca.pop) and leaves nothing live across it in the caller. An entry
// owned by a goroutine always has a header (goc.alloca.push takes the entry
// and pushes; the pop of the last header gives it back), so the inline push
// does not test for an empty pool.
using namespace dyn;
constexpr uint64_t DynHeader = HeaderBytes;
// Larger requests are a size computation gone wrong (and would overflow the
// bounds arithmetic below).
constexpr uint64_t MaxRequest = 1ULL << 48;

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

// Write a header at At (i64) and make it the top; the cursor goes Bytes past
// it.
static void writeHeader(IRBuilder<> &B, Value *E, Value *At, Value *Depth, Value *Prev,
                        Value *Bytes) {
  Value *H = ptrAt(B, At);
  storeField(B, H, HPrev, Prev);
  storeField(B, H, HDepth, Depth);
  B.CreateStore(E, field(B, H, HEntry));
  Value *Body = B.CreateAdd(At, B.getInt64(DynHeader));
  storeField(B, E, ETop, Body);
  storeField(B, E, ECur, B.CreateAdd(Body, Bytes));
}

// goc.alloca.push(bytes, depth word) -> header: a function's first
// allocation in full: find or claim the entry, pop the headers of dead frames
// (frameDead), take a new segment if need be, push. The addresses it returns
// and takes are integers; the caller stores the mark in its scope slot.
static Function *pushFn(Module &M) {
  LLVMContext &C = M.getContext();
  auto *I64 = Type::getInt64Ty(C);
  Function *F = coldHelper(M, "goc.alloca.push", FunctionType::get(I64, {I64, I64}, false));
  if (!F->empty())
    return F;
  auto BB = [&](const char *N) { return BasicBlock::Create(C, N, F); };
  BasicBlock *Entry = BB("entry"), *Scan = BB("scan"), *Probe = BB("probe"), *Dead = BB("dead"),
             *Push = BB("push"), *Grow = BB("push.grow"), *Store = BB("store");
  IRBuilder<> B(Entry);
  Value *Bytes = F->getArg(0), *Depth = F->getArg(1);
  Value *E = ownEntry(B, M, Kind::Pool);
  B.CreateBr(Scan);
  B.SetInsertPoint(Scan);
  Value *T = loadField(B, E, ETop);
  Value *HI = B.CreateSub(T, B.getInt64(DynHeader));
  Value *H = ptrAt(B, HI);
  B.CreateCondBr(B.CreateICmpEQ(T, B.getInt64(0)), Push, Probe);
  B.SetInsertPoint(Probe);
  B.CreateCondBr(frameDead(B, Depth, H, HI), Dead, Push);
  B.SetInsertPoint(Dead);
  setCursor(B, E, H);
  storeField(B, E, ETop, loadField(B, H, HPrev));
  B.CreateBr(Scan);

  B.SetInsertPoint(Push);
  Value *Cur = loadField(B, E, ECur);
  Value *Need = B.CreateAdd(Bytes, B.getInt64(DynHeader));
  Value *Room = B.CreateICmpULE(Need, B.CreateSub(loadField(B, E, EEnd), Cur));
  B.CreateCondBr(Room, Store, Grow);
  B.SetInsertPoint(Grow);
  Value *Fresh = addrOf(B, growPool(B, E, Need));
  B.CreateBr(Store);
  B.SetInsertPoint(Store);
  PHINode *At = B.CreatePHI(I64, 2, "at");
  At->addIncoming(Cur, Push);
  At->addIncoming(Fresh, Grow);
  writeHeader(B, E, At, Depth, loadField(B, E, ETop), Bytes);
  B.CreateRet(At);
  return F;
}

// --fast-stack-alloca (goc-uptr-inline -goc-inline-dynalloc): pool bump, not a call.
Function *inlineDynAllocPool(Module &M) {
  LLVMContext &C = M.getContext();
  auto *I64 = Type::getInt64Ty(C);
  auto *I32 = Type::getInt32Ty(C);
  auto *Ptr = PointerType::getUnqual(C);
  auto *Null = ConstantPointerNull::get(Ptr);
  auto *FT = FunctionType::get(Ptr, {I64, Ptr}, false);
  Function *F = alwaysInlineUptr(M, "goc.inline.dynalloc", FT);
  if (!F->empty())
    return F;
  auto BB = [&](const char *N) { return BasicBlock::Create(C, N, F); };
  BasicBlock *Entry = BB("entry"), *Bad = BB("bad"), *Check = BB("check"), *First = BB("first"),
             *Top = BB("top"), *Deep = BB("top.deep"), *Mark = BB("top.mark"), *Room = BB("room"),
             *Store = BB("store"), *Idle = BB("idle"), *Again = BB("again"), *Slow = BB("slow"),
             *Pushed = BB("pushed"),
             *Bump = BB("bump"), *GrowB = BB("bump.grow"), *Ok = BB("ok");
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

  // No call before the header is written: one read of g.stack.hi serves.
  B.SetInsertPoint(First);
  Value *Hi = tlsGWord(B, 8);
  Depths D = scopeDepths(B, Hi, Scope);
  HomeEntry Home = homeEntry(B, M, Kind::Pool);
  Value *E = Home.E;
  B.CreateCondBr(Home.Mine, Top, Idle);
  // The outermost frame, usually: the pool is empty (top is 0).
  B.SetInsertPoint(Idle);
  Value *Left = leftIdle(B, Home);
  B.CreateCondBr(Left, Again, Slow);
  B.SetInsertPoint(Again);
  B.CreateCondBr(retakeEntry(B, Home), Room, Slow);
  // frameDead, one test at a time.
  B.SetInsertPoint(Top);
  Value *T = loadField(B, E, ETop);
  Value *HI = B.CreateSub(T, B.getInt64(DynHeader));
  Value *H = ptrAt(B, HI);
  Value *HD = B.CreateLoad(I32, field(B, H, HDepth));
  B.CreateCondBr(B.CreateICmpULT(HD, D.Slot), Mark, Deep);
  B.SetInsertPoint(Deep);
  Value *HF = B.CreateLoad(I32, field(B, H, HDepth + 4));
  B.CreateCondBr(B.CreateICmpEQ(HF, D.Frame), Mark, Slow);
  B.SetInsertPoint(Mark);
  Value *Slot = B.CreateLoad(I64, ptrAt(B, B.CreateSub(Hi, B.CreateZExt(HD, I64))));
  B.CreateCondBr(B.CreateICmpEQ(Slot, HI), Room, Slow);
  B.SetInsertPoint(Room);
  PHINode *Prev = B.CreatePHI(I64, 2, "prev");
  Prev->addIncoming(B.getInt64(0), Again);
  Prev->addIncoming(T, Mark);
  Value *Cur0 = loadField(B, E, ECur);
  Value *Need0 = B.CreateAdd(Aligned, B.getInt64(DynHeader));
  B.CreateCondBr(B.CreateICmpULE(Need0, B.CreateSub(loadField(B, E, EEnd), Cur0)), Store, Slow);
  B.SetInsertPoint(Store);
  writeHeader(B, E, Cur0, depthWord(B, D), Prev, Aligned);
  B.CreateBr(Pushed);
  B.SetInsertPoint(Slow);
  Value *Cur1 = B.CreateCall(pushFn(M), {Aligned, depthWord(B, D)});
  B.CreateBr(Pushed);
  B.SetInsertPoint(Pushed);
  PHINode *At = B.CreatePHI(I64, 2, "at");
  At->addIncoming(Cur0, Store);
  At->addIncoming(Cur1, Slow);
  B.CreateStore(ptrAt(B, At), Scope);
  B.CreateRet(ptrAt(B, B.CreateAdd(At, B.getInt64(DynHeader))));

  // Native alloca does not zero, and neither does the pool.
  B.SetInsertPoint(Bump);
  Value *EB = B.CreateLoad(Ptr, field(B, Mark0, HEntry));
  Value *Cur = loadField(B, EB, ECur);
  Value *Room1 = B.CreateSub(loadField(B, EB, EEnd), Cur);
  B.CreateCondBr(B.CreateICmpUGT(Aligned, Room1), GrowB, Ok);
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

// A mark is a header of the calling goroutine's pool: a corrupt scope traps.
// Returns the entry.
static Value *checkMark(IRBuilder<> &B, Function *F, Value *Mark) {
  return headerEntry(B, F, Mark, "alloca pool watermark corrupt");
}

// goc.alloca.pop(header): goc_dynrelease in full. Everything above the header
// is the function's or a dead callee's.
static Function *popFn(Module &M) {
  LLVMContext &C = M.getContext();
  Function *F = coldHelper(M, "goc.alloca.pop",
                           FunctionType::get(Type::getVoidTy(C), {PointerType::getUnqual(C)}, false));
  if (!F->empty())
    return F;
  BasicBlock *Entry = BasicBlock::Create(C, "entry", F);
  BasicBlock *GiveBack = BasicBlock::Create(C, "giveback", F);
  BasicBlock *Done = BasicBlock::Create(C, "done", F);
  IRBuilder<> B(Entry);
  Value *Mark = F->getArg(0);
  Value *E = checkMark(B, F, Mark);
  setCursor(B, E, Mark);
  Value *Prev = loadField(B, Mark, HPrev);
  storeField(B, E, ETop, Prev);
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

// goc_shadow_block(after, size): the blocks of the calling goroutine's pool,
// newest first, for a conservative garbage collector. A block is a segment
// without its header, up to the cursor it had when the next one was taken.
Function *shadowBlockFn(Module &M) {
  LLVMContext &C = M.getContext();
  auto *Ptr = PointerType::getUnqual(C);
  auto *Null = ConstantPointerNull::get(Ptr);
  Function *F = coldHelper(M, "goc.shadow.block", FunctionType::get(Ptr, {Ptr, Ptr}, false));
  if (!F->empty())
    return F;
  auto BB = [&](const char *N) { return BasicBlock::Create(C, N, F); };
  BasicBlock *Entry = BB("entry"), *Newest = BB("newest"), *Empty = BB("empty"),
             *Older = BB("older"), *Block = BB("block"), *End = BB("end");
  IRBuilder<> B(Entry);
  Value *After = F->getArg(0);
  B.CreateCondBr(B.CreateICmpEQ(After, Null), Newest, Older);

  B.SetInsertPoint(Newest);
  Value *E = ownEntry(B, M, Kind::Pool);
  Value *Base = loadField(B, E, EBase), *Cur = loadField(B, E, ECur);
  BasicBlock *NewestEnd = B.GetInsertBlock();
  B.CreateCondBr(B.CreateICmpEQ(loadField(B, E, ETop), B.getInt64(0)), Empty, Block);
  // It had no entry before, and an entry always has a header.
  B.SetInsertPoint(Empty);
  releaseEntry(B, E);
  B.CreateBr(End);

  B.SetInsertPoint(Older);
  Value *Seg = ptrAt(B, B.CreateSub(addrOf(B, After), B.getInt64(SegHeaderBytes)));
  Value *Prev = loadField(B, Seg, SPrev), *PrevCur = loadField(B, Seg, SCur);
  B.CreateCondBr(B.CreateICmpEQ(Prev, B.getInt64(0)), End, Block);

  B.SetInsertPoint(Block);
  PHINode *S = B.CreatePHI(B.getInt64Ty(), 2), *Hi = B.CreatePHI(B.getInt64Ty(), 2);
  S->addIncoming(Base, NewestEnd);
  S->addIncoming(Prev, Older);
  Hi->addIncoming(Cur, NewestEnd);
  Hi->addIncoming(PrevCur, Older);
  Value *Lo = B.CreateAdd(S, B.getInt64(SegHeaderBytes));
  B.CreateStore(B.CreateSub(Hi, Lo), F->getArg(1));
  B.CreateRet(ptrAt(B, Lo));
  B.SetInsertPoint(End);
  B.CreateRet(Null);
  return F;
}

Function *inlineDynReleasePool(Module &M) {
  LLVMContext &C = M.getContext();
  auto *Ptr = PointerType::getUnqual(C);
  auto *Null = ConstantPointerNull::get(Ptr);
  auto *FT = FunctionType::get(Type::getVoidTy(C), {Ptr}, false);
  Function *F = alwaysInlineUptr(M, "goc.inline.dynrelease", FT);
  if (!F->empty())
    return F;
  auto BB = [&](const char *N) { return BasicBlock::Create(C, N, F); };
  BasicBlock *Entry = BB("entry"), *Bad = BB("bad"), *Empty = BB("empty"), *Check = BB("check"),
             *Mine = BB("mine"), *Here = BB("here"), *Pop = BB("pop"), *Last = BB("last"),
             *GiveBack = BB("giveback"), *Slow = BB("slow"), *Done = BB("done");
  IRBuilder<> B(Entry);
  Value *Scope = F->getArg(0);
  B.CreateCondBr(B.CreateICmpEQ(Scope, Null), Bad, Empty);
  B.SetInsertPoint(Bad);
  emitUptrFatal(B, M, "missing dynamic alloca scope");
  B.SetInsertPoint(Empty);
  Value *Mark = B.CreateLoad(Ptr, Scope);
  B.CreateCondBr(B.CreateICmpEQ(Mark, Null), Done, Check);
  // The usual pop: the goroutine's own pool, the header in its current
  // segment.
  B.SetInsertPoint(Check);
  Value *E = B.CreateLoad(Ptr, field(B, Mark, HEntry));
  B.CreateCondBr(ownsEntry(B, E), Mine, Slow);
  B.SetInsertPoint(Mine);
  B.CreateCondBr(headerInCurrentSegment(B, E, Mark), Here, Slow);
  B.SetInsertPoint(Here);
  Value *Prev = loadField(B, Mark, HPrev);
  B.CreateCondBr(B.CreateICmpNE(Prev, B.getInt64(0)), Pop, Last);
  B.SetInsertPoint(Pop);
  storeField(B, E, ECur, addrOf(B, Mark));
  storeField(B, E, ETop, Prev);
  B.CreateBr(Done);
  // The outermost frame that allocated: the pool is empty, give it back.
  B.SetInsertPoint(Last);
  B.CreateCondBr(poolGrew(B, E), Slow, GiveBack);
  B.SetInsertPoint(GiveBack);
  storeField(B, E, ECur, addrOf(B, Mark));
  storeField(B, E, ETop, Prev);
  releaseEntry(B, E);
  B.CreateBr(Done);
  B.SetInsertPoint(Slow);
  B.CreateCall(popFn(M), {Mark});
  B.CreateBr(Done);
  // The scope slot is not cleared: the function is returning, and one that is
  // entered again clears it first.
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
