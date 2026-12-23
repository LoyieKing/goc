//===- SMDynSeg.cpp - segments of the dynamic-alloca pools --------------===//
//
// A goroutine's pool (SMDynAlloc.cpp) is a chain of segments, so that it can
// grow as far as the goroutine stack it stands in for (Go stacks reach 1 GiB)
// without every goroutine reserving that much address space up front
// (docs/design/shadow-stack.md §6).
//
// The first segment (FirstSegBytes) is mapped when the table entry is first
// taken and stays with the entry. When a push does not fit, growPool takes
// the next segment: the spare if it is big enough, otherwise a fresh mmap
// twice the size of the current one (at most MaxSegBytes, at least what the
// push needs). The space left at the end of the old segment is not used. A
// frame's region may span segments: its header stays where it was pushed
// and later allocations go to the new segment.
//
// Moving the cursor back below a segment (a return, a dead frame dropped,
// a VLA scope restored) pops it: first the headers in it, then the segment,
// which becomes the spare. Only one spare is kept, so a call chain that
// crosses a segment boundary over and over maps nothing after the first
// time. When the pool empties and the entry is given back, trimPool returns
// what a deep recursion took: the chain goes back to the first segment, the
// spare is unmapped, and the first segment keeps KeepBytes resident.
//
// The helpers are cold internal functions, one copy per module; the inline
// fast paths only compare against the current segment's bounds.

#include "SMDynTable.h"

#include "llvm/Support/CommandLine.h"

using namespace llvm;

static cl::opt<uint64_t> ShadowStackMax(
    "goc-shadow-stack-max", cl::init(1ULL << 30),
    cl::desc("Most bytes a goroutine's dynamic-alloca pool (VLAs, alloca, "
             "--shadow-stack frames) may hold before it is FATAL"));

namespace goc::sm::dyn {

static constexpr uint64_t SegGranule = 64 << 10;

static uint64_t limitBytes() {
  return std::max<uint64_t>(ShadowStackMax, SegGranule);
}
static uint64_t firstSegBytes() {
  uint64_t L = limitBytes() & ~(SegGranule - 1);
  return std::min(FirstSegBytes, std::max(L, SegGranule));
}

static Value *ptrAt(IRBuilder<> &B, Value *Addr) {
  return B.CreateIntToPtr(Addr, B.getPtrTy());
}
static Value *loadAt(IRBuilder<> &B, Value *Addr, uint64_t Off) {
  return loadField(B, ptrAt(B, Addr), Off);
}
static Value *asInt(IRBuilder<> &B, Value *P) {
  return P->getType()->isPointerTy() ? B.CreatePtrToInt(P, B.getInt64Ty()) : P;
}

// Addr in [Seg + SegHeaderBytes, End]: the cursor may stand at End; a
// segment mapped right after another never matches the other's End, since
// Seg itself is excluded.
static Value *inSegment(IRBuilder<> &B, Value *Seg, Value *End, Value *Addr) {
  Value *Lo = B.CreateAdd(Seg, B.getInt64(SegHeaderBytes));
  return B.CreateICmpULE(B.CreateSub(Addr, Lo), B.CreateSub(End, Lo));
}

Value *inCurrentSegment(IRBuilder<> &B, Value *E, Value *Addr) {
  return inSegment(B, loadField(B, E, EBase), loadField(B, E, EEnd), asInt(B, Addr));
}

Value *headerInCurrentSegment(IRBuilder<> &B, Value *E, Value *Header) {
  Value *Base = loadField(B, E, EBase);
  return B.CreateICmpULT(B.CreateSub(asInt(B, Header), Base),
                         B.CreateSub(loadField(B, E, EEnd), Base));
}

static void munmapRaw(IRBuilder<> &B, Module &M, Value *Addr, Value *Len) {
  emitRawSyscall3(B, M, {11, 215, 73}, Addr, Len, B.getInt64(0));
}
// MADV_DONTNEED on Linux; MADV_FREE on Darwin, whose DONTNEED keeps the pages.
static void madviseFreeRaw(IRBuilder<> &B, Module &M, Value *Addr, Value *Len) {
  uint64_t Advice = gocDarwin(M) ? 5 : 4;
  emitRawSyscall3(B, M, {28, 233, 75}, Addr, Len, B.getInt64(Advice));
}

Function *coldHelper(Module &M, StringRef Name, FunctionType *FT) {
  if (Function *F = M.getFunction(Name))
    return F;
  auto *F = Function::Create(FT, GlobalValue::InternalLinkage, Name, M);
  F->setDoesNotThrow();
  F->addFnAttr(Attribute::NoInline);
  F->addFnAttr(Attribute::Cold);
  return F;
}

// Pop the current segment: its headers, then the segment itself, which
// becomes the spare (an older spare is unmapped).
static void popSegment(IRBuilder<> &B, Function *F, Value *E) {
  LLVMContext &C = F->getContext();
  Module &M = *F->getParent();
  BasicBlock *Head = BasicBlock::Create(C, "pop.head", F);
  BasicBlock *Pop = BasicBlock::Create(C, "pop.header", F);
  BasicBlock *Seg = BasicBlock::Create(C, "pop.seg", F);
  BasicBlock *Unmap = BasicBlock::Create(C, "pop.unmap", F);
  BasicBlock *Keep = BasicBlock::Create(C, "pop.keep", F);
  B.CreateBr(Head);
  B.SetInsertPoint(Head);
  Value *Base = loadField(B, E, EBase), *End = loadField(B, E, EEnd);
  Value *T = loadField(B, E, ETop);
  Value *H = B.CreateSub(T, B.getInt64(HeaderBytes));
  Value *Mine = B.CreateAnd(B.CreateICmpNE(T, B.getInt64(0)), inSegment(B, Base, End, H));
  B.CreateCondBr(Mine, Pop, Seg);
  B.SetInsertPoint(Pop);
  storeField(B, E, ETop, loadAt(B, H, HPrev));
  B.CreateBr(Head);

  B.SetInsertPoint(Seg);
  Value *Prev = loadAt(B, Base, SPrev);
  storeField(B, E, ETotal, B.CreateSub(loadField(B, E, ETotal), loadAt(B, Base, SSize)));
  storeField(B, E, EBase, Prev);
  storeField(B, E, EEnd, B.CreateAdd(Prev, loadAt(B, Prev, SSize)));
  storeField(B, E, ECur, loadAt(B, Base, SCur));
  Value *Old = loadField(B, E, ESpare);
  storeField(B, E, ESpare, Base);
  B.CreateCondBr(B.CreateICmpNE(Old, B.getInt64(0)), Unmap, Keep);
  B.SetInsertPoint(Unmap);
  munmapRaw(B, M, Old, loadAt(B, Old, SSize));
  B.CreateBr(Keep);
  B.SetInsertPoint(Keep);
}

// goc.alloca.grow(entry, need) -> cursor of the new current segment.
static Function *growFn(Module &M) {
  LLVMContext &C = M.getContext();
  auto *I64 = Type::getInt64Ty(C);
  auto *Ptr = PointerType::getUnqual(C);
  Function *F = coldHelper(M, "goc.alloca.grow", FunctionType::get(Ptr, {Ptr, I64}, false));
  if (!F->empty())
    return F;
  auto BB = [&](const char *N) { return BasicBlock::Create(C, N, F); };
  BasicBlock *Entry = BB("entry"), *Over = BB("over"), *Size = BB("size"),
             *HaveSpare = BB("spare"), *Drop = BB("spare.drop"), *Map = BB("map"),
             *NoMem = BB("nomem"), *Take = BB("take");
  IRBuilder<> B(Entry);
  Value *E = F->getArg(0), *Need = F->getArg(1);
  uint64_t L = limitBytes();
  // The fast paths reject sizes above 2^48, so none of this overflows.
  Value *Min = B.CreateAnd(B.CreateAdd(Need, B.getInt64(SegHeaderBytes + SegGranule - 1)),
                           B.getInt64(~(SegGranule - 1)));
  Value *Total = loadField(B, E, ETotal);
  Value *Room = B.CreateSub(B.getInt64(L), Total);
  B.CreateCondBr(B.CreateICmpUGT(Min, Room), Over, Size);
  B.SetInsertPoint(Over);
  std::string Msg = "alloca pool exhausted (over -goc-shadow-stack-max, " +
                    std::to_string(L >> 20) + " MiB)";
  emitUptrFatal(B, M, Msg.c_str());

  B.SetInsertPoint(Size);
  Value *Cur = loadAt(B, loadField(B, E, EBase), SSize);
  Value *Twice = B.CreateBinaryIntrinsic(Intrinsic::umin, B.CreateShl(Cur, 1),
                                         B.getInt64(MaxSegBytes));
  Value *Want = B.CreateBinaryIntrinsic(Intrinsic::umax, Twice, Min);
  Want = B.CreateBinaryIntrinsic(Intrinsic::umin, Want, Room);
  Want = B.CreateAnd(Want, B.getInt64(~(SegGranule - 1)));
  Want = B.CreateBinaryIntrinsic(Intrinsic::umax, Want, Min);
  Value *Spare = loadField(B, E, ESpare);
  B.CreateCondBr(B.CreateICmpNE(Spare, B.getInt64(0)), HaveSpare, Map);
  // The spare serves if it holds the push and fits under the limit.
  B.SetInsertPoint(HaveSpare);
  Value *SpareSize = loadAt(B, Spare, SSize);
  Value *Fits = B.CreateAnd(B.CreateICmpUGE(SpareSize, Min), B.CreateICmpULE(SpareSize, Room));
  storeField(B, E, ESpare, B.getInt64(0));
  B.CreateCondBr(Fits, Take, Drop);
  B.SetInsertPoint(Drop);
  munmapRaw(B, M, Spare, SpareSize);
  B.CreateBr(Map);
  B.SetInsertPoint(Map);
  Value *Mem = emitRawMmap(B, M, Want);
  BasicBlock *MapEnd = B.GetInsertBlock();
  B.CreateCondBr(B.CreateICmpUGE(Mem, B.getInt64(-4096)), NoMem, Take);
  B.SetInsertPoint(NoMem);
  emitUptrFatal(B, M, "alloca pool: mmap failed");

  B.SetInsertPoint(Take);
  PHINode *Seg = B.CreatePHI(I64, 2, "seg");
  Seg->addIncoming(Spare, HaveSpare);
  Seg->addIncoming(Mem, MapEnd);
  PHINode *Bytes = B.CreatePHI(I64, 2, "bytes");
  Bytes->addIncoming(SpareSize, HaveSpare);
  Bytes->addIncoming(Want, MapEnd);
  storeField(B, ptrAt(B, Seg), SPrev, loadField(B, E, EBase));
  storeField(B, ptrAt(B, Seg), SSize, Bytes);
  storeField(B, ptrAt(B, Seg), SCur, loadField(B, E, ECur));
  storeField(B, E, EBase, Seg);
  storeField(B, E, EEnd, B.CreateAdd(Seg, Bytes));
  storeField(B, E, ETotal, B.CreateAdd(loadField(B, E, ETotal), Bytes));
  Value *Body = B.CreateAdd(Seg, B.getInt64(SegHeaderBytes));
  storeField(B, E, ECur, Body);
  B.CreateRet(ptrAt(B, Body));
  return F;
}

// goc.alloca.unwind(entry, addr, must) -> found: if addr lies in a segment
// of the chain, pop the segments above it and set the cursor to addr.
static Function *unwindFn(Module &M) {
  LLVMContext &C = M.getContext();
  auto *I64 = Type::getInt64Ty(C);
  auto *I1 = Type::getInt1Ty(C);
  auto *Ptr = PointerType::getUnqual(C);
  Function *F = coldHelper(M, "goc.alloca.unwind", FunctionType::get(I1, {Ptr, I64, I1}, false));
  if (!F->empty())
    return F;
  auto BB = [&](const char *N) { return BasicBlock::Create(C, N, F); };
  BasicBlock *Entry = BB("entry"), *Find = BB("find"), *Older = BB("older"),
             *Missing = BB("missing"), *Corrupt = BB("corrupt"), *No = BB("no"),
             *Pops = BB("pops"), *Pop = BB("pop"), *Set = BB("set");
  IRBuilder<> B(Entry);
  Value *E = F->getArg(0), *Addr = F->getArg(1), *Must = F->getArg(2);
  Value *Base = loadField(B, E, EBase);
  B.CreateBr(Find);
  B.SetInsertPoint(Find);
  PHINode *S = B.CreatePHI(I64, 2, "seg");
  S->addIncoming(Base, Entry);
  Value *SEnd = B.CreateAdd(S, loadAt(B, S, SSize));
  B.CreateCondBr(inSegment(B, S, SEnd, Addr), Pops, Older);
  B.SetInsertPoint(Older);
  Value *Prev = loadAt(B, S, SPrev);
  S->addIncoming(Prev, Older);
  B.CreateCondBr(B.CreateICmpEQ(Prev, B.getInt64(0)), Missing, Find);
  B.SetInsertPoint(Missing);
  B.CreateCondBr(Must, Corrupt, No);
  B.SetInsertPoint(Corrupt);
  emitUptrFatal(B, M, "alloca pool watermark corrupt");
  B.SetInsertPoint(No);
  B.CreateRet(B.getFalse());

  B.SetInsertPoint(Pops);
  B.CreateCondBr(B.CreateICmpEQ(loadField(B, E, EBase), S), Set, Pop);
  B.SetInsertPoint(Pop);
  popSegment(B, F, E);
  B.CreateBr(Pops);
  B.SetInsertPoint(Set);
  storeField(B, E, ECur, Addr);
  B.CreateRet(B.getTrue());
  return F;
}

// goc.alloca.trim(entry): see trimPool.
static Function *trimFn(Module &M) {
  LLVMContext &C = M.getContext();
  auto *Ptr = PointerType::getUnqual(C);
  Function *F = coldHelper(M, "goc.alloca.trim",
                           FunctionType::get(Type::getVoidTy(C), {Ptr}, false));
  if (!F->empty())
    return F;
  auto BB = [&](const char *N) { return BasicBlock::Create(C, N, F); };
  BasicBlock *Entry = BB("entry"), *Unmap = BB("unmap"), *Done = BB("done");
  IRBuilder<> B(Entry);
  Value *E = F->getArg(0);
  Value *First = loadField(B, E, EFirst);
  Value *Body = B.CreateAdd(First, B.getInt64(SegHeaderBytes));
  B.CreateCall(unwindFn(M), {E, Body, B.getTrue()});
  Value *Spare = loadField(B, E, ESpare);
  B.CreateCondBr(B.CreateICmpNE(Spare, B.getInt64(0)), Unmap, Done);
  B.SetInsertPoint(Unmap);
  munmapRaw(B, M, Spare, loadAt(B, Spare, SSize));
  storeField(B, E, ESpare, B.getInt64(0));
  B.CreateBr(Done);
  B.SetInsertPoint(Done);
  uint64_t FS = firstSegBytes();
  if (FS > KeepBytes)
    madviseFreeRaw(B, M, B.CreateAdd(First, B.getInt64(KeepBytes)), B.getInt64(FS - KeepBytes));
  B.CreateRetVoid();
  return F;
}

Value *growPool(IRBuilder<> &B, Value *E, Value *Need) {
  Module &M = *B.GetInsertBlock()->getModule();
  return B.CreateCall(growFn(M), {E, Need});
}

Value *unwindTo(IRBuilder<> &B, Value *E, Value *Addr) {
  Module &M = *B.GetInsertBlock()->getModule();
  return B.CreateCall(unwindFn(M), {E, asInt(B, Addr), B.getFalse()});
}

void setCursor(IRBuilder<> &B, Value *E, Value *Addr) {
  Function *F = B.GetInsertBlock()->getParent();
  LLVMContext &C = F->getContext();
  BasicBlock *Here = BasicBlock::Create(C, "cursor.here", F);
  BasicBlock *Below = BasicBlock::Create(C, "cursor.below", F);
  BasicBlock *Done = BasicBlock::Create(C, "cursor.set", F);
  Value *A = asInt(B, Addr);
  B.CreateCondBr(inCurrentSegment(B, E, A), Here, Below);
  B.SetInsertPoint(Here);
  storeField(B, E, ECur, A);
  B.CreateBr(Done);
  B.SetInsertPoint(Below);
  B.CreateCall(unwindFn(*F->getParent()), {E, A, B.getTrue()});
  B.CreateBr(Done);
  B.SetInsertPoint(Done);
}

// Only a pool that grew past its first segment has anything to return; the
// common case (a C call that stayed in it) makes no system call.
Value *poolGrew(IRBuilder<> &B, Value *E) {
  return B.CreateOr(B.CreateICmpNE(loadField(B, E, EBase), loadField(B, E, EFirst)),
                    B.CreateICmpNE(loadField(B, E, ESpare), B.getInt64(0)));
}
void trimPool(IRBuilder<> &B, Value *E) {
  Function *F = B.GetInsertBlock()->getParent();
  LLVMContext &C = F->getContext();
  BasicBlock *Trim = BasicBlock::Create(C, "trim", F);
  BasicBlock *Done = BasicBlock::Create(C, "trimmed", F);
  B.CreateCondBr(poolGrew(B, E), Trim, Done);
  B.SetInsertPoint(Trim);
  B.CreateCall(trimFn(*F->getParent()), {E});
  B.CreateBr(Done);
  B.SetInsertPoint(Done);
}

void mapFirstSegment(IRBuilder<> &B, Value *E) {
  Function *F = B.GetInsertBlock()->getParent();
  Module &M = *F->getParent();
  LLVMContext &C = F->getContext();
  BasicBlock *NoMem = BasicBlock::Create(C, "nomem", F);
  BasicBlock *Mapped = BasicBlock::Create(C, "mapped", F);
  uint64_t FS = firstSegBytes();
  Value *Seg = emitRawMmap(B, M, B.getInt64(FS));
  B.CreateCondBr(B.CreateICmpUGE(Seg, B.getInt64(-4096)), NoMem, Mapped);
  B.SetInsertPoint(NoMem);
  emitUptrFatal(B, M, "alloca pool: mmap failed");
  B.SetInsertPoint(Mapped);
  storeField(B, ptrAt(B, Seg), SPrev, B.getInt64(0));
  storeField(B, ptrAt(B, Seg), SSize, B.getInt64(FS));
  storeField(B, E, EBase, Seg);
  storeField(B, E, EEnd, B.CreateAdd(Seg, B.getInt64(FS)));
  storeField(B, E, ETotal, B.getInt64(FS));
  storeField(B, E, ESpare, B.getInt64(0));
}

} // namespace goc::sm::dyn
