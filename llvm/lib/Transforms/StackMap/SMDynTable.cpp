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
// A table entry is {g, base, off, top}: the owning g (0: free), base (the
// pool, 256 MiB of address space mmapped the first time the entry is taken
// and kept for whoever takes it next; 1 in the heap table; 0: never used),
// the cursor and the top of the shadow stack. Each shadow-stack frame starts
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
// used (g = 0, base = 0), and takes the first free one on the way (g = 0)
// with a CAS if it has none. Slots only ever go from never used to used,
// chunks are only ever appended, and a goroutine takes a slot only when none
// before it on its sequence is free, so its own entry always lies before the
// first never-used slot. When its shadow stack becomes empty (the outermost
// C frame that allocated returns) the goroutine gives the entry back. If it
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
// Home slot of g: Fibonacci hashing of the g address.
static Value *homeIndex(IRBuilder<> &B, Value *G) {
  Value *H = B.CreateMul(B.CreateLShr(G, B.getInt64(4)), B.getInt64(0x9E3779B97F4A7C15ULL));
  return B.CreateLShr(H, B.getInt64(64 - TabBits));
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
             *Link = BB("grow.link"), *Claim = BB("claim"), *Won = BB("won"),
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
  B.CreateCondBr(B.CreateICmpNE(Owner, B.getInt64(0)), Next, Free);
  // A free slot: the first one is the candidate; a never-used one ends the
  // search (this goroutine owns nothing further on).
  B.SetInsertPoint(Free);
  Value *First = B.CreateSelect(B.CreateICmpEQ(Cand, Null), E, Cand);
  Value *Base0 = loadAtomic(B, E, EBase);
  B.CreateCondBr(B.CreateICmpEQ(Base0, B.getInt64(0)), Claim, Next);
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
  Value *Got = B.CreateAtomicCmpXchg(field(B, Pick, EG), B.getInt64(0), G, MaybeAlign(8),
                                     AtomicOrdering::AcquireRelease, AtomicOrdering::Monotonic);
  // Lost the race for it: look again from the start.
  Chunk->addIncoming(Tab, Claim);
  I->addIncoming(B.getInt64(0), Claim);
  Cand->addIncoming(Null, Claim);
  B.CreateCondBr(B.CreateExtractValue(Got, 1), Won, Loop);

  B.SetInsertPoint(Won);
  Value *Base = loadField(B, Pick, EBase);
  if (K == Kind::Pool) {
    BasicBlock *Map = BB("map"), *NoMem = BB("nomem"), *Mapped = BB("mapped");
    B.CreateCondBr(B.CreateICmpEQ(Base, B.getInt64(0)), Map, Ready);
    B.SetInsertPoint(Map);
    Value *Pool = emitRawMmap(B, M, B.getInt64(PoolBytes));
    B.CreateCondBr(B.CreateICmpUGE(Pool, B.getInt64(-4096)), NoMem, Mapped);
    B.SetInsertPoint(NoMem);
    emitUptrFatal(B, M, "alloca pool: mmap failed");
    B.SetInsertPoint(Mapped);
    storeAtomic(B, Pick, EBase, Pool, AtomicOrdering::Monotonic);
  } else {
    storeAtomic(B, Pick, EBase, B.getInt64(1), AtomicOrdering::Monotonic);
  }
  B.CreateBr(Ready);
  // A free entry has an empty shadow stack: it was given back empty.
  B.SetInsertPoint(Ready);
  storeField(B, Pick, EOff, B.getInt64(0));
  storeField(B, Pick, ETop, B.getInt64(0));
  B.CreateRet(Pick);
  return F;
}

// The goroutine's entry: its home slot if it owns that, else the slow path.
Value *ownEntry(IRBuilder<> &B, Module &M, Kind K) {
  Value *G = B.CreatePtrToInt(tlsG(B), B.getInt64Ty());
  Value *Home = homeIndex(B, G);
  Value *HomeE = entryAt(B, table(M, K), Home);
  Function *F = B.GetInsertBlock()->getParent();
  BasicBlock *Cur = B.GetInsertBlock();
  BasicBlock *Slow = BasicBlock::Create(M.getContext(), "claim", F);
  BasicBlock *Join = BasicBlock::Create(M.getContext(), "entry.ok", F);
  B.CreateCondBr(B.CreateICmpEQ(loadOwner(B, HomeE), G), Join, Slow);
  B.SetInsertPoint(Slow);
  Value *Claimed = B.CreateCall(claim(M, K), {G, Home});
  B.CreateBr(Join);
  B.SetInsertPoint(Join);
  PHINode *E = B.CreatePHI(B.getPtrTy(), 2, "entry");
  E->addIncoming(HomeE, Cur);
  E->addIncoming(Claimed, Slow);
  return E;
}

// A header's entry must be the calling goroutine's: a corrupt scope (or one
// from another goroutine's frame) traps instead of corrupting a shadow stack.
Value *headerEntry(IRBuilder<> &B, Function *F, Value *Header, const char *Msg) {
  LLVMContext &C = F->getContext();
  Module &M = *F->getParent();
  BasicBlock *Corrupt = BasicBlock::Create(C, "corrupt", F);
  BasicBlock *Ok = BasicBlock::Create(C, "entry.mine", F);
  Value *E = B.CreateLoad(B.getPtrTy(), field(B, Header, HEntry));
  Value *G = B.CreatePtrToInt(tlsG(B), B.getInt64Ty());
  B.CreateCondBr(B.CreateICmpEQ(loadOwner(B, E), G), Ok, Corrupt);
  B.SetInsertPoint(Corrupt);
  emitUptrFatal(B, M, Msg);
  B.SetInsertPoint(Ok);
  return E;
}

void releaseEntry(IRBuilder<> &B, Value *E) {
  storeAtomic(B, E, EG, B.getInt64(0), AtomicOrdering::Release);
}

Value *scopeDepth(IRBuilder<> &B, Value *Scope) {
  return B.CreateSub(tlsGWord(B, 8), B.CreatePtrToInt(Scope, B.getInt64Ty()));
}

// A header at depth >= Depth belongs to a frame at least as deep as the
// calling one, which cannot be live (a live frame is an ancestor, strictly
// shallower). A shallower header is live only if its frame's scope slot,
// at g.stack.hi - depth (inside the live part of the stack, above the
// calling frame), still holds the header's mark: a live frame keeps its mark there until
// it returns, and the slot moves with the stack as the depth stays. A
// different word there proves the frame gone (its slot was reused); the
// same word may be stale, and keeps the header. This is what frees the
// frames a goroutine left behind on a g that a new goroutine reuses.
Value *frameDead(IRBuilder<> &B, Value *Scope, Value *Depth, Value *Header) {
  auto *I64 = B.getInt64Ty();
  Value *HD = loadField(B, Header, HDepth);
  Value *Deeper = B.CreateICmpUGE(HD, Depth);
  Value *SlotAddr = B.CreateSub(tlsGWord(B, 8), HD);
  // Only read the slot when it is above the calling frame.
  Value *Addr = B.CreateSelect(Deeper, B.CreatePtrToInt(Scope, I64), SlotAddr);
  Value *Slot = B.CreateLoad(I64, B.CreateIntToPtr(Addr, B.getPtrTy()));
  Value *Moved = B.CreateICmpNE(Slot, loadField(B, Header, HMark));
  return B.CreateOr(Deeper, Moved);
}

} // namespace goc::sm::dyn
