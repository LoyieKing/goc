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
// one panic to the next. JS_DEFAULT_STACK_SIZE is 1 MiB, but the goc CLI sets
// --stack-size 16384 KiB (EarleyBoyer and deep recursion exceed 1 MiB of
// nested frames), so a pool matches that limit and does not trap before
// QuickJS's own stack check.
using namespace dyn;
constexpr uint64_t DynPoolBytes = PoolBytes;
constexpr uint64_t DynHeader = HeaderBytes;

static Value *ownEntry(IRBuilder<> &B, Module &M) { return dyn::ownEntry(B, M, Kind::Pool); }

// Pop headers above NewOff (their frames are gone) and set the cursor.
static void dropTo(IRBuilder<> &B, Function *F, Value *E, Value *Base, Value *NewOff) {
  LLVMContext &C = F->getContext();
  BasicBlock *Head = BasicBlock::Create(C, "drop.head", F);
  BasicBlock *Pop = BasicBlock::Create(C, "drop.pop", F);
  BasicBlock *Done = BasicBlock::Create(C, "drop.done", F);
  storeField(B, E, EOff, NewOff);
  B.CreateBr(Head);
  B.SetInsertPoint(Head);
  Value *T = loadField(B, E, ETop);
  B.CreateCondBr(B.CreateICmpUGT(T, NewOff), Pop, Done);
  B.SetInsertPoint(Pop);
  Value *H = B.CreateGEP(B.getInt8Ty(), Base, B.CreateSub(T, B.getInt64(DynHeader)));
  storeField(B, E, ETop, loadField(B, H, HPrev));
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
  BasicBlock *Entry = BasicBlock::Create(C, "entry", F);
  BasicBlock *Bad = BasicBlock::Create(C, "bad", F);
  BasicBlock *Check = BasicBlock::Create(C, "check", F);
  BasicBlock *First = BasicBlock::Create(C, "first", F);
  BasicBlock *Bump = BasicBlock::Create(C, "bump", F);
  BasicBlock *Exhaust = BasicBlock::Create(C, "exhaust", F);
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
  Value *E = ownEntry(B, M);
  Value *Base = B.CreateIntToPtr(loadField(B, E, EBase), Ptr);
  Value *Depth = scopeDepth(B, Scope);
  BasicBlock *Scan = BasicBlock::Create(C, "scan", F, Bump);
  BasicBlock *Probe = BasicBlock::Create(C, "probe", F, Bump);
  BasicBlock *Dead = BasicBlock::Create(C, "dead", F, Bump);
  BasicBlock *Push = BasicBlock::Create(C, "push", F, Bump);
  B.CreateBr(Scan);
  // Pop the headers of dead frames (frameDead).
  B.SetInsertPoint(Scan);
  Value *T = loadField(B, E, ETop);
  Value *HOff = B.CreateSub(T, B.getInt64(DynHeader));
  Value *H = B.CreateGEP(I8, Base, HOff);
  B.CreateCondBr(B.CreateICmpEQ(T, B.getInt64(0)), Push, Probe);
  B.SetInsertPoint(Probe);
  B.CreateCondBr(frameDead(B, Scope, Depth, H), Dead, Push);
  B.SetInsertPoint(Dead);
  storeField(B, E, EOff, HOff);
  storeField(B, E, ETop, loadField(B, H, HPrev));
  B.CreateBr(Scan);

  B.SetInsertPoint(Push);
  Value *Cur0 = loadField(B, E, EOff);
  Value *Need0 = B.CreateAdd(Aligned, B.getInt64(DynHeader));
  Value *Room0 = B.CreateICmpULE(Need0, B.CreateSub(B.getInt64(DynPoolBytes), Cur0));
  BasicBlock *Store = BasicBlock::Create(C, "store", F, Bump);
  B.CreateCondBr(Room0, Store, Exhaust);
  B.SetInsertPoint(Store);
  Value *NewH = B.CreateGEP(I8, Base, Cur0);
  storeField(B, NewH, HPrev, loadField(B, E, ETop));
  storeField(B, NewH, HDepth, Depth);
  B.CreateStore(E, field(B, NewH, HEntry));
  B.CreateStore(NewH, field(B, NewH, HMark));
  Value *Body0 = B.CreateAdd(Cur0, B.getInt64(DynHeader));
  storeField(B, E, ETop, Body0);
  B.CreateStore(NewH, Scope);
  storeField(B, E, EOff, B.CreateAdd(Body0, Aligned));
  B.CreateRet(B.CreateGEP(I8, Base, Body0));

  // Native alloca does not zero, and neither does the pool.
  B.SetInsertPoint(Bump);
  Value *EB = B.CreateLoad(Ptr, field(B, Mark0, HEntry));
  Value *Cur = loadField(B, EB, EOff);
  Value *Left = B.CreateSub(B.getInt64(DynPoolBytes), Cur);
  BasicBlock *Ok = BasicBlock::Create(C, "ok", F);
  B.CreateCondBr(B.CreateICmpUGT(Aligned, Left), Exhaust, Ok);
  B.SetInsertPoint(Exhaust);
  emitUptrFatal(B, M, "alloca pool exhausted");
  B.SetInsertPoint(Ok);
  storeField(B, EB, EOff, B.CreateAdd(Cur, Aligned));
  Value *BaseB = B.CreateIntToPtr(loadField(B, EB, EBase), Ptr);
  B.CreateRet(B.CreateGEP(I8, BaseB, Cur));
  return F;
}

// A mark is a header in the calling goroutine's pool, below the cursor: a
// corrupt scope traps. Returns the entry.
static Value *checkMark(IRBuilder<> &B, Function *F, Value *Mark) {
  LLVMContext &C = F->getContext();
  Module &M = *F->getParent();
  const char *Msg = "alloca pool watermark corrupt";
  Value *E = headerEntry(B, F, Mark, Msg);
  BasicBlock *Corrupt = BasicBlock::Create(C, "corrupt", F);
  BasicBlock *Ok = BasicBlock::Create(C, "mark.ok", F);
  Value *MarkOff = B.CreateSub(B.CreatePtrToInt(Mark, B.getInt64Ty()), loadField(B, E, EBase));
  B.CreateCondBr(B.CreateICmpULE(MarkOff, loadField(B, E, EOff)), Ok, Corrupt);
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
  Value *Off = B.CreateSub(B.CreatePtrToInt(Mark, B.getInt64Ty()), loadField(B, E, EBase));
  storeField(B, E, EOff, Off);
  storeField(B, E, ETop, loadField(B, Mark, HPrev));
  B.CreateStore(Null, Scope);
  B.CreateCondBr(B.CreateICmpEQ(Off, B.getInt64(0)), GiveBack, Done);
  // The outermost frame that allocated: the pool is empty, give it back.
  B.SetInsertPoint(GiveBack);
  releaseEntry(B, E);
  B.CreateBr(Done);
  B.SetInsertPoint(Done);
  B.CreateRetVoid();
  return F;
}

// goc_dynsave / goc_dynrestore on the pool (a VLA's scope): the mark is the
// cursor's address; restoring it drops every byte bumped since, the
// function's own and (LIFO) nothing of a callee's. It never drops the
// function's own header, which may have been pushed after the save. Save
// pushes the header first if the function has none, so both find the
// goroutine's pool through it.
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
  Value *Base = B.CreateIntToPtr(loadField(B, E, EBase), Ptr);
  B.CreateRet(B.CreateGEP(B.getInt8Ty(), Base, loadField(B, E, EOff)));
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
  BasicBlock *Entry = BasicBlock::Create(C, "entry", F);
  BasicBlock *Bad = BasicBlock::Create(C, "bad", F);
  BasicBlock *Check = BasicBlock::Create(C, "check", F);
  BasicBlock *Corrupt = BasicBlock::Create(C, "corrupt", F);
  BasicBlock *Ok = BasicBlock::Create(C, "mark.ok", F);
  IRBuilder<> B(Entry);
  Value *Scope = F->getArg(0);
  Value *Mark = F->getArg(1);
  B.CreateCondBr(B.CreateICmpEQ(Scope, Null), Bad, Check);
  B.SetInsertPoint(Bad);
  emitUptrFatal(B, M, "missing dynamic alloca scope");
  // The function's own header (pushed by the save at the latest) names the
  // pool; the mark must lie in it.
  B.SetInsertPoint(Check);
  Value *Own = B.CreateLoad(Ptr, Scope);
  Value *E = checkMark(B, F, Own);
  Value *Base = loadField(B, E, EBase);
  Value *MarkOff = B.CreateSub(B.CreatePtrToInt(Mark, B.getInt64Ty()), Base);
  B.CreateCondBr(B.CreateICmpULE(MarkOff, B.getInt64(DynPoolBytes)), Ok, Corrupt);
  B.SetInsertPoint(Corrupt);
  emitUptrFatal(B, M, "alloca pool watermark corrupt");
  B.SetInsertPoint(Ok);
  // The mark may lie above the cursor: the first allocation after the save
  // (a callee's) can have taken back dead frames' space below it. Nothing
  // above the cursor is live, so keep the cursor.
  Value *Cur = loadField(B, E, EOff);
  Value *To = B.CreateSelect(B.CreateICmpULT(MarkOff, Cur), MarkOff, Cur);
  Value *OwnEnd = B.CreateAdd(B.CreateSub(B.CreatePtrToInt(Own, B.getInt64Ty()), Base),
                              B.getInt64(DynHeader));
  Value *Keep = B.CreateICmpULT(To, OwnEnd);
  dropTo(B, F, E, B.CreateIntToPtr(Base, Ptr), B.CreateSelect(Keep, OwnEnd, To));
  B.CreateRetVoid();
  return F;
}

} // namespace goc::sm
