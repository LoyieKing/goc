//===- SMDynTable.cpp - per-goroutine tables of the dynamic-alloca API -===//
//
// Dynamic allocas (docs/design/runtime.md §5) live off the goroutine stack,
// on a shadow stack per goroutine: a bump pool under --fast-stack-alloca
// (SMDynAlloc.cpp), a chain of malloc blocks otherwise (SMDynHeap.cpp).
// Either way a goroutine finds its shadow stack through a table keyed by the
// g pointer, so that a Go panic (or Goexit) that discards C frames leaves
// their allocations where the next allocation of the same goroutine finds
// and drops them.
//
// A table entry (SMDynTable.h) holds the owning g, the top of the
// shadow stack and, for a pool, its segments (SMDynSeg.cpp): the first is
// mapped the first time the entry is taken and kept for whoever takes it
// next ("first" is 1 in the heap table and 0 while never used). Each
// shadow-stack frame starts
// with a 32-byte header {prev, depth, entry, mark}; depth is g.stack.hi minus
// the address of the function's scope slot. It grows with the call depth
// and does not change when the stack is copied.
//
// The table lives in BSS and needs no init call. Every module that uses it
// defines it linkonce under the same goc.* name; the converter keeps goc.*
// data names verbatim (no package prefix) and DUPOK, so the Go linker keeps
// one copy for the whole program. It is a chunk of 16384 entries followed by
// a pointer to the next chunk; claim mmaps another chunk when every entry of
// the last one is taken, so the number of goroutines is not limited.
//
// A goroutine owns at most one entry. It looks for it along its probe
// sequence -- from its home slot (a hash of g) around the first chunk, then
// from the same index around each later chunk -- up to the first slot never
// used (g = 0, first = 0), and takes the first free one on the way with a
// CAS if it has none. Slots only ever go from never used to used,
// chunks are only ever appended, and a goroutine takes a slot only when none
// before it on its sequence is free, so its own entry always lies before the
// first never-used slot. When its shadow stack becomes empty (the outermost
// C frame that allocated returns) the goroutine gives the entry back: it
// marks the owner word free but keeps its g in it (g|1). A home slot that
// still says so was taken by nobody since, and its goroutine owns nothing
// else, so it takes the slot again without the search. If the goroutine
// exits with frames left over by a panic, the entry stays with its g until
// the runtime reuses that g for a new goroutine, which inherits it.

#include "SMDynTable.h"

namespace goc::sm::dyn {

static GlobalVariable *table(Module &M, Kind K) {
  StringRef Name = K == Kind::Pool ? "goc.alloca.tab" : "goc.alloca.htab";
  if (GlobalVariable *G = M.getGlobalVariable(Name, true))
    return G;
  LLVMContext &C = M.getContext();
  auto *I64 = Type::getInt64Ty(C);
  auto *Entries = ArrayType::get(ArrayType::get(I64, EntryBytes / 8), TabSize);
  auto *Ty = StructType::get(C, {Entries, I64});
  auto *G = new GlobalVariable(M, Ty, false, GlobalValue::LinkOnceAnyLinkage,
                               ConstantAggregateZero::get(Ty), Name);
  G->setVisibility(GlobalValue::HiddenVisibility);
  G->setAlignment(Align(64));
  return G;
}

// The owner field is read by other goroutines probing the table.
static Value *loadOwner(IRBuilder<> &B, Value *E) {
  LoadInst *L = B.CreateLoad(B.getInt64Ty(), field(B, E, EG));
  L->setAtomic(AtomicOrdering::Monotonic);
  L->setAlignment(Align(8));
  return L;
}
static Value *loadAtomic(IRBuilder<> &B, Value *P, uint64_t Off) {
  LoadInst *L = B.CreateLoad(B.getInt64Ty(), field(B, P, Off));
  L->setAtomic(AtomicOrdering::Acquire);
  L->setAlignment(Align(8));
  return L;
}
static void storeAtomic(IRBuilder<> &B, Value *P, uint64_t Off, Value *V,
                        AtomicOrdering O) {
  StoreInst *S = B.CreateStore(V, field(B, P, Off));
  S->setAtomic(O);
  S->setAlignment(Align(8));
}
static Value *entryAt(IRBuilder<> &B, Value *Chunk, Value *Idx) {
  return B.CreateGEP(B.getInt8Ty(), Chunk, B.CreateMul(Idx, B.getInt64(EntryBytes)));
}
// Home slot of g: Fibonacci hashing of the low 32 bits of g / 16 (a 32-bit
// constant is one or two instructions).
static Value *homeIndex(IRBuilder<> &B, Value *G) {
  Value *L = B.CreateTrunc(B.CreateLShr(G, B.getInt64(4)), B.getInt32Ty());
  Value *H = B.CreateMul(L, B.getInt32(0x9E3779B9U));
  return B.CreateZExt(B.CreateLShr(H, B.getInt32(32 - TabBits)), B.getInt64Ty());
}
static Value *idleOwner(IRBuilder<> &B, Value *G) { return B.CreateOr(G, B.getInt64(1)); }
// Never owned, or given back.
static Value *isFree(IRBuilder<> &B, Value *Owner) {
  return B.CreateOr(B.CreateICmpEQ(Owner, B.getInt64(0)),
                    B.CreateTrunc(Owner, B.getInt1Ty()));
}
static Value *takeEntry(IRBuilder<> &B, Value *E, Value *Was, Value *G) {
  Value *Got = B.CreateAtomicCmpXchg(field(B, E, EG), Was, G, MaybeAlign(8),
                                     AtomicOrdering::AcquireRelease, AtomicOrdering::Monotonic);
  return B.CreateExtractValue(Got, 1);
}

// goc.alloca.claim / goc.alloca.hclaim(g, home index) -> entry: the slow
// path of finding the goroutine's entry. One cold internal copy per module.
static Function *claim(Module &M, Kind K) {
  StringRef Name = K == Kind::Pool ? "goc.alloca.claim" : "goc.alloca.hclaim";
  if (Function *F = M.getFunction(Name))
    return F;
  LLVMContext &C = M.getContext();
  auto *I64 = Type::getInt64Ty(C);
  auto *Ptr = PointerType::getUnqual(C);
  auto *F = Function::Create(FunctionType::get(Ptr, {I64, I64}, false),
                             GlobalValue::InternalLinkage, Name, M);
  F->setDoesNotThrow();
  F->addFnAttr(Attribute::NoInline);
  F->addFnAttr(Attribute::Cold);
  Value *Tab = table(M, K);
  auto *Null = ConstantPointerNull::get(Ptr);
  Value *G = F->getArg(0), *Home = F->getArg(1);
  auto BB = [&](const char *N) { return BasicBlock::Create(C, N, F); };
  BasicBlock *Entry = BB("entry"), *Loop = BB("loop"), *Mine = BB("mine"),
             *Taken = BB("taken"), *Free = BB("free"), *Next = BB("next"),
             *End = BB("chunk.end"), *Follow = BB("chunk.follow"),
             *Last = BB("chunk.last"), *Grow = BB("grow"), *GrowFail = BB("grow.fail"),
             *Link = BB("grow.link"), *Claim = BB("claim"), *Try = BB("try"),
             *Lost = BB("lost"), *Won = BB("won"),
             *Ready = BB("ready");
  IRBuilder<> B(Entry);
  B.CreateBr(Loop);

  // Walk the probe sequence: chunk, index in it, first free slot seen.
  B.SetInsertPoint(Loop);
  PHINode *Chunk = B.CreatePHI(Ptr, 5, "chunk");
  PHINode *I = B.CreatePHI(I64, 5, "i");
  PHINode *Cand = B.CreatePHI(Ptr, 5, "cand");
  Chunk->addIncoming(Tab, Entry);
  I->addIncoming(B.getInt64(0), Entry);
  Cand->addIncoming(Null, Entry);
  Value *E = entryAt(B, Chunk, B.CreateAnd(B.CreateAdd(Home, I), B.getInt64(TabSize - 1)));
  Value *Owner = loadOwner(B, E);
  B.CreateCondBr(B.CreateICmpEQ(Owner, G), Mine, Taken);
  B.SetInsertPoint(Mine);
  B.CreateRet(E);
  B.SetInsertPoint(Taken);
  B.CreateCondBr(isFree(B, Owner), Free, Next);
  // A free slot: the first one is the candidate; a never-used one ends the
  // search (this goroutine owns nothing further on).
  B.SetInsertPoint(Free);
  Value *First = B.CreateSelect(B.CreateICmpEQ(Cand, Null), E, Cand);
  Value *Used = loadAtomic(B, E, EFirst);
  B.CreateCondBr(B.CreateICmpEQ(Used, B.getInt64(0)), Claim, Next);
  B.SetInsertPoint(Next);
  PHINode *CandN = B.CreatePHI(Ptr, 2);
  CandN->addIncoming(Cand, Taken);
  CandN->addIncoming(First, Free);
  Value *INext = B.CreateAdd(I, B.getInt64(1));
  Chunk->addIncoming(Chunk, Next);
  I->addIncoming(INext, Next);
  Cand->addIncoming(CandN, Next);
  B.CreateCondBr(B.CreateICmpULT(INext, B.getInt64(TabSize)), Loop, End);

  // Every slot of this chunk is used: go on to the next chunk.
  B.SetInsertPoint(End);
  Value *NextChunk = loadAtomic(B, Chunk, ChunkNext);
  B.CreateCondBr(B.CreateICmpNE(NextChunk, B.getInt64(0)), Follow, Last);
  B.SetInsertPoint(Follow);
  Value *NextPtr = B.CreateIntToPtr(NextChunk, Ptr);
  Chunk->addIncoming(NextPtr, Follow);
  I->addIncoming(B.getInt64(0), Follow);
  Cand->addIncoming(CandN, Follow);
  B.CreateBr(Loop);
  // The last chunk: take the free slot seen, or append a chunk.
  B.SetInsertPoint(Last);
  B.CreateCondBr(B.CreateICmpEQ(CandN, Null), Grow, Claim);
  B.SetInsertPoint(Grow);
  Value *Mem = emitRawMmap(B, M, B.getInt64(ChunkBytes));
  B.CreateCondBr(B.CreateICmpUGE(Mem, B.getInt64(-4096)), GrowFail, Link);
  B.SetInsertPoint(GrowFail);
  emitUptrFatal(B, M, "alloca table: mmap failed");
  // Another goroutine may have appended one first: walk into that one (this
  // chunk is lost; the race needs 16384 goroutines in C code at once).
  B.SetInsertPoint(Link);
  Value *Cas = B.CreateAtomicCmpXchg(field(B, Chunk, ChunkNext), B.getInt64(0), Mem,
                                     MaybeAlign(8), AtomicOrdering::AcquireRelease,
                                     AtomicOrdering::Acquire);
  Value *Appended = B.CreateSelect(B.CreateExtractValue(Cas, 1), Mem,
                                   B.CreateExtractValue(Cas, 0));
  Chunk->addIncoming(B.CreateIntToPtr(Appended, Ptr), Link);
  I->addIncoming(B.getInt64(0), Link);
  Cand->addIncoming(Null, Link);
  B.CreateBr(Loop);

  B.SetInsertPoint(Claim);
  PHINode *Pick = B.CreatePHI(Ptr, 2, "pick");
  Pick->addIncoming(First, Free);
  Pick->addIncoming(CandN, Last);
  // Its owner word may have changed since the walk saw it free.
  Value *Was = loadOwner(B, Pick);
  B.CreateCondBr(isFree(B, Was), Try, Lost);
  B.SetInsertPoint(Try);
  B.CreateCondBr(takeEntry(B, Pick, Was, G), Won, Lost);
  // Lost the race for it: look again from the start.
  B.SetInsertPoint(Lost);
  Chunk->addIncoming(Tab, Lost);
  I->addIncoming(B.getInt64(0), Lost);
  Cand->addIncoming(Null, Lost);
  B.CreateBr(Loop);

  B.SetInsertPoint(Won);
  if (K == Kind::Pool) {
    BasicBlock *Map = BB("map");
    B.CreateCondBr(B.CreateICmpEQ(loadField(B, Pick, EFirst), B.getInt64(0)), Map, Ready);
    B.SetInsertPoint(Map);
    mapFirstSegment(B, Pick);
    storeAtomic(B, Pick, EFirst, loadField(B, Pick, EBase), AtomicOrdering::Monotonic);
    B.CreateBr(Ready);
    // A free entry has an empty pool, trimmed back to its first segment
    // when it was given back.
    B.SetInsertPoint(Ready);
    Value *Body = B.CreateAdd(loadField(B, Pick, EBase), B.getInt64(SegHeaderBytes));
    storeField(B, Pick, ECur, Body);
  } else {
    storeAtomic(B, Pick, EFirst, B.getInt64(1), AtomicOrdering::Monotonic);
    B.CreateBr(Ready);
    B.SetInsertPoint(Ready);
  }
  storeField(B, Pick, ETop, B.getInt64(0));
  B.CreateRet(Pick);
  return F;
}

HomeEntry homeEntry(IRBuilder<> &B, Module &M, Kind K) {
  HomeEntry H;
  H.G = B.CreatePtrToInt(tlsG(B), B.getInt64Ty());
  H.Index = homeIndex(B, H.G);
  H.E = entryAt(B, table(M, K), H.Index);
  H.Owner = loadOwner(B, H.E);
  H.Mine = B.CreateICmpEQ(H.Owner, H.G);
  return H;
}

Value *leftIdle(IRBuilder<> &B, const HomeEntry &H) {
  return B.CreateICmpEQ(H.Owner, idleOwner(B, H.G));
}
Value *retakeEntry(IRBuilder<> &B, const HomeEntry &H) {
  return takeEntry(B, H.E, idleOwner(B, H.G), H.G);
}

// The goroutine's entry: its home slot if it owns that, or gave it back and
// nobody took it since; else the search.
Value *ownEntry(IRBuilder<> &B, Module &M, Kind K) {
  Function *F = B.GetInsertBlock()->getParent();
  LLVMContext &C = M.getContext();
  HomeEntry H = homeEntry(B, M, K);
  BasicBlock *Cur = B.GetInsertBlock();
  BasicBlock *Idle = BasicBlock::Create(C, "entry.idle", F);
  BasicBlock *Again = BasicBlock::Create(C, "entry.again", F);
  BasicBlock *Slow = BasicBlock::Create(C, "claim", F);
  BasicBlock *Join = BasicBlock::Create(C, "entry.ok", F);
  B.CreateCondBr(H.Mine, Join, Idle);
  B.SetInsertPoint(Idle);
  B.CreateCondBr(leftIdle(B, H), Again, Slow);
  B.SetInsertPoint(Again);
  B.CreateCondBr(retakeEntry(B, H), Join, Slow);
  B.SetInsertPoint(Slow);
  Value *Claimed = B.CreateCall(claim(M, K), {H.G, H.Index});
  B.CreateBr(Join);
  B.SetInsertPoint(Join);
  PHINode *E = B.CreatePHI(B.getPtrTy(), 3, "entry");
  E->addIncoming(H.E, Cur);
  E->addIncoming(H.E, Again);
  E->addIncoming(Claimed, Slow);
  return E;
}

Value *ownsEntry(IRBuilder<> &B, Value *E) {
  return B.CreateICmpEQ(loadOwner(B, E), B.CreatePtrToInt(tlsG(B), B.getInt64Ty()));
}

// A header's entry must be the calling goroutine's: a corrupt scope (or one
// from another goroutine's frame) traps instead of corrupting a shadow stack.
Value *headerEntry(IRBuilder<> &B, Function *F, Value *Header, const char *Msg) {
  LLVMContext &C = F->getContext();
  Module &M = *F->getParent();
  BasicBlock *Corrupt = BasicBlock::Create(C, "corrupt", F);
  BasicBlock *Ok = BasicBlock::Create(C, "entry.mine", F);
  Value *E = B.CreateLoad(B.getPtrTy(), field(B, Header, HEntry));
  B.CreateCondBr(ownsEntry(B, E), Ok, Corrupt);
  B.SetInsertPoint(Corrupt);
  emitUptrFatal(B, M, Msg);
  B.SetInsertPoint(Ok);
  return E;
}

void releaseEntry(IRBuilder<> &B, Value *E) {
  storeAtomic(B, E, EG, idleOwner(B, loadOwner(B, E)), AtomicOrdering::Release);
}

// The stack pointer. goc frames have a fixed size (dynamic allocas are on
// the pool), so it is the same everywhere in a function's body. Marked as a
// side effect: it must not move across a call (which may move the stack)
// away from the read of g.stack.hi it is compared with.
static Value *stackPointer(IRBuilder<> &B) {
  Module &M = *B.GetInsertBlock()->getModule();
  auto *FT = FunctionType::get(B.getInt64Ty(), false);
  InlineAsm *IA = gocArchArm64(M) ? InlineAsm::get(FT, "mov $0, sp", "=r", true)
                                  : InlineAsm::get(FT, "movq %rsp, $0", "=r", true);
  CallInst *CI = B.CreateCall(IA);
  CI->setDoesNotThrow();
  return CI;
}

// A header's depth word: the scope slot's depth (g.stack.hi minus its
// address) in the low half, the machine frame's (g.stack.hi minus SP) in the
// high half. Both are below 2^32 (a Go stack is at most 1 GiB) and survive
// stack copies.
Depths scopeDepths(IRBuilder<> &B, Value *Hi, Value *Scope) {
  auto *I32 = B.getInt32Ty();
  Value *SP = stackPointer(B);
  return {B.CreateTrunc(B.CreateSub(Hi, B.CreatePtrToInt(Scope, B.getInt64Ty())), I32),
          B.CreateTrunc(B.CreateSub(Hi, SP), I32)};
}
Value *depthWord(IRBuilder<> &B, Depths D) {
  auto *I64 = B.getInt64Ty();
  return B.CreateOr(B.CreateZExt(D.Slot, I64), B.CreateShl(B.CreateZExt(D.Frame, I64), 32));
}

// A header whose scope slot is at least as deep as the calling one's belongs
// to a frame at least as deep as the calling one, which cannot be live (a
// live frame is an ancestor, strictly shallower) -- unless it was pushed from
// the same machine frame: a function inlined into another brings its own
// scope slot along, and the two slots may lie either way round. Every other
// header is live only if its frame's scope slot, at g.stack.hi - depth
// (inside the live part of the stack: above the calling frame, or in it),
// still holds the header's mark: a live frame keeps its mark there until it
// returns, and the slot moves with the stack as the depth stays. A different
// word there proves the frame gone (its slot was reused; a function entered
// again at the same place clears its slot on entry); the same word may be
// stale, and keeps the header. This is what frees the frames a goroutine
// left behind on a g that a new goroutine reuses. The pool's inline path
// (SMDynAlloc.cpp) makes the same test with branches.
Value *frameDead(IRBuilder<> &B, Value *Depth, Value *Header, Value *Mark) {
  Value *Low = B.getInt64(0xffffffffULL);
  Value *HW = loadField(B, Header, HDepth);
  Value *HD = B.CreateAnd(HW, Low);
  Value *Deeper = B.CreateICmpUGE(HD, B.CreateAnd(Depth, Low));
  Value *SameFrame = B.CreateICmpEQ(B.CreateLShr(HW, 32), B.CreateLShr(Depth, 32));
  Value *Gone = B.CreateAnd(Deeper, B.CreateNot(SameFrame));
  Value *SlotAddr = B.CreateIntToPtr(B.CreateSub(tlsGWord(B, 8), HD), B.getPtrTy());
  // Only read the slot when it is in or above the calling frame; read
  // something harmless (g's first word) otherwise.
  Value *Slot = B.CreateLoad(B.getInt64Ty(), B.CreateSelect(Gone, tlsG(B), SlotAddr));
  return B.CreateOr(Gone, B.CreateICmpNE(Slot, Mark));
}

} // namespace goc::sm::dyn
