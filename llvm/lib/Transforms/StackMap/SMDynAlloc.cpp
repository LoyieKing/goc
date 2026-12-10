//===- SMDynAlloc.cpp - goc_dynalloc and friends ----------------------===//
//
// Bodies of the dynamic-alloca API (docs/design/runtime.md §5): a bump pool
// per goroutine under --fast-stack-alloca, malloc/free otherwise.
// goc-uptr-inline (SMUptrInline.cpp) calls these through uptrHelperFor.

#include "Goc/Internal/StackMap.h"

using namespace llvm;

namespace goc::sm {

// Alloca pools: one per goroutine that is inside C code using them, found
// through a table keyed by the g pointer. A table entry is
// {g, base, off, top}: the owning g (0: free), the pool (16 MiB of address
// space, mmapped the first time the entry is taken and kept for whoever
// takes it next), the cursor (bytes used) and the end of the top header
// (0: no header). The table lives in BSS and needs no init call. Every
// module that bumps it defines it linkonce under the same goc.* name; the
// converter keeps goc.* data names verbatim (no package prefix) and DUPOK, so
// the Go linker keeps one copy for the whole program. JS_DEFAULT_STACK_SIZE
// is 1 MiB, but the goc CLI sets --stack-size 16384 KiB (EarleyBoyer and
// deep recursion exceed 1 MiB of nested frames), so a pool matches that
// limit and does not trap before QuickJS's own stack check.
//
// A goroutine owns at most one entry. It looks for it along the probe
// sequence from its home slot (a hash of g) up to the first slot never used
// (g = 0, base = 0), and takes the first free one on the way (g = 0) with a
// CAS if it has none. Slots only ever go from never used to used, and a
// goroutine takes a slot only when none before it on its sequence is free,
// so its own entry always lies before the first never-used slot. When the
// cursor returns to 0 (the outermost C frame that allocated returns), the
// goroutine gives the entry back.
//
// A pool is a shadow stack of the goroutine's C frames. A function's first
// allocation pushes a 32-byte header {previous top, depth, entry, 0} and the
// function keeps the header's address as its mark; returning pops back to
// it. depth is g.stack.hi minus the address of the function's scope slot:
// it grows with the call depth and does not change when the stack is
// copied. A Go panic (or Goexit) that discards C frames skips their pops,
// so their regions stay on the pool and the goroutine keeps the entry; the
// next first allocation at depth d pops every header with depth >= d first.
// Those frames cannot be live: a live frame is an ancestor of the current
// one, and lies strictly shallower. The garbage left over is bounded by the
// stack depth and does not grow from one panic to the next. If the
// goroutine exits with it, the entry stays with its g until the runtime
// reuses that g for a new goroutine, which inherits it the same way.
constexpr uint64_t DynPoolBytes = 16ULL << 20;
constexpr uint64_t DynHeader = 32;
constexpr unsigned DynTabBits = 14;
constexpr uint64_t DynTabSize = 1ULL << DynTabBits;
constexpr uint64_t DynEntry = 32;
// Entry fields.
constexpr uint64_t EG = 0, EBase = 8, EOff = 16, ETop = 24;
// Header fields.
constexpr uint64_t HPrev = 0, HDepth = 8, HEntry = 16;

static GlobalVariable *dynTable(Module &M) {
  StringRef Name = "goc.alloca.tab";
  if (GlobalVariable *G = M.getGlobalVariable(Name, true))
    return G;
  LLVMContext &C = M.getContext();
  auto *Ty = ArrayType::get(ArrayType::get(Type::getInt64Ty(C), DynEntry / 8), DynTabSize);
  auto *G = new GlobalVariable(M, Ty, false, GlobalValue::LinkOnceAnyLinkage,
                               ConstantAggregateZero::get(Ty), Name);
  G->setVisibility(GlobalValue::HiddenVisibility);
  G->setAlignment(Align(64));
  return G;
}

static Value *field(IRBuilder<> &B, Value *P, uint64_t Off) {
  return B.CreateConstInBoundsGEP1_64(B.getInt8Ty(), P, Off);
}
static Value *loadField(IRBuilder<> &B, Value *P, uint64_t Off) {
  return B.CreateLoad(B.getInt64Ty(), field(B, P, Off));
}
static void storeField(IRBuilder<> &B, Value *P, uint64_t Off, Value *V) {
  B.CreateStore(V, field(B, P, Off));
}
// The owner field is read by other goroutines probing the table.
static Value *loadOwner(IRBuilder<> &B, Value *E) {
  LoadInst *L = B.CreateLoad(B.getInt64Ty(), field(B, E, EG));
  L->setAtomic(AtomicOrdering::Monotonic);
  L->setAlignment(Align(8));
  return L;
}
static Value *entryAt(IRBuilder<> &B, Value *Tab, Value *Idx) {
  return B.CreateGEP(B.getInt8Ty(), Tab, B.CreateMul(Idx, B.getInt64(DynEntry)));
}
// Home slot of g: Fibonacci hashing of the g address.
static Value *homeIndex(IRBuilder<> &B, Value *G) {
  Value *H = B.CreateMul(B.CreateLShr(G, B.getInt64(4)), B.getInt64(0x9E3779B97F4A7C15ULL));
  return B.CreateLShr(H, B.getInt64(64 - DynTabBits));
}

// goc.alloca.claim(g, home index) -> entry: the slow path of finding the
// goroutine's entry (see above). One cold internal copy per module.
static Function *dynClaim(Module &M) {
  if (Function *F = M.getFunction("goc.alloca.claim"))
    return F;
  LLVMContext &C = M.getContext();
  auto *I64 = Type::getInt64Ty(C);
  auto *Ptr = PointerType::getUnqual(C);
  auto *F = Function::Create(FunctionType::get(Ptr, {I64, I64}, false),
                             GlobalValue::InternalLinkage, "goc.alloca.claim", M);
  F->setDoesNotThrow();
  F->addFnAttr(Attribute::NoInline);
  F->addFnAttr(Attribute::Cold);
  Value *Tab = dynTable(M);
  auto *Null = ConstantPointerNull::get(Ptr);
  Value *G = F->getArg(0), *Home = F->getArg(1);
  BasicBlock *Entry = BasicBlock::Create(C, "entry", F);
  BasicBlock *Loop = BasicBlock::Create(C, "loop", F);
  BasicBlock *Mine = BasicBlock::Create(C, "mine", F);
  BasicBlock *Taken = BasicBlock::Create(C, "taken", F);
  BasicBlock *Free = BasicBlock::Create(C, "free", F);
  BasicBlock *Next = BasicBlock::Create(C, "next", F);
  BasicBlock *Full = BasicBlock::Create(C, "full", F);
  BasicBlock *Claim = BasicBlock::Create(C, "claim", F);
  BasicBlock *Won = BasicBlock::Create(C, "won", F);
  BasicBlock *Map = BasicBlock::Create(C, "map", F);
  BasicBlock *NoMem = BasicBlock::Create(C, "nomem", F);
  BasicBlock *Mapped = BasicBlock::Create(C, "mapped", F);
  BasicBlock *Ready = BasicBlock::Create(C, "ready", F);
  IRBuilder<> B(Entry);
  B.CreateBr(Loop);

  B.SetInsertPoint(Loop);
  PHINode *I = B.CreatePHI(I64, 3, "i");
  PHINode *Cand = B.CreatePHI(Ptr, 3, "cand");
  I->addIncoming(B.getInt64(0), Entry);
  Cand->addIncoming(Null, Entry);
  Value *E = entryAt(B, Tab, B.CreateAnd(B.CreateAdd(Home, I), B.getInt64(DynTabSize - 1)));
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
  LoadInst *Base0 = B.CreateLoad(I64, field(B, E, EBase));
  Base0->setAtomic(AtomicOrdering::Monotonic);
  B.CreateCondBr(B.CreateICmpEQ(Base0, B.getInt64(0)), Claim, Next);
  B.SetInsertPoint(Next);
  PHINode *CandN = B.CreatePHI(Ptr, 2);
  CandN->addIncoming(Cand, Taken);
  CandN->addIncoming(First, Free);
  Value *INext = B.CreateAdd(I, B.getInt64(1));
  I->addIncoming(INext, Next);
  Cand->addIncoming(CandN, Next);
  BasicBlock *More = BasicBlock::Create(C, "more", F, Full);
  B.CreateCondBr(B.CreateICmpULT(INext, B.getInt64(DynTabSize)), Loop, More);
  B.SetInsertPoint(More);
  B.CreateCondBr(B.CreateICmpEQ(CandN, Null), Full, Claim);
  B.SetInsertPoint(Full);
  emitUptrFatal(B, M, "alloca pool table full (too many goroutines in C code with "
                      "dynamic allocas at once; build with --no-fast-stack-alloca)");

  B.SetInsertPoint(Claim);
  PHINode *Pick = B.CreatePHI(Ptr, 2, "pick");
  Pick->addIncoming(First, Free);
  Pick->addIncoming(CandN, More);
  Value *Cas = B.CreateAtomicCmpXchg(field(B, Pick, EG), B.getInt64(0), G, MaybeAlign(8),
                                     AtomicOrdering::AcquireRelease, AtomicOrdering::Monotonic);
  // Lost the race for it: look again from the start.
  B.CreateCondBr(B.CreateExtractValue(Cas, 1), Won, Loop);
  I->addIncoming(B.getInt64(0), Claim);
  Cand->addIncoming(Null, Claim);

  B.SetInsertPoint(Won);
  Value *Base = loadField(B, Pick, EBase);
  B.CreateCondBr(B.CreateICmpEQ(Base, B.getInt64(0)), Map, Ready);
  B.SetInsertPoint(Map);
  Value *Mem = emitRawMmap(B, M, B.getInt64(DynPoolBytes));
  B.CreateCondBr(B.CreateICmpUGE(Mem, B.getInt64(-4096)), NoMem, Mapped);
  B.SetInsertPoint(NoMem);
  emitUptrFatal(B, M, "alloca pool: mmap failed");
  B.SetInsertPoint(Mapped);
  StoreInst *SB = B.CreateStore(Mem, field(B, Pick, EBase));
  SB->setAtomic(AtomicOrdering::Monotonic);
  SB->setAlignment(Align(8));
  B.CreateBr(Ready);
  // A free entry has an empty pool: it was given back at cursor 0.
  B.SetInsertPoint(Ready);
  storeField(B, Pick, EOff, B.getInt64(0));
  storeField(B, Pick, ETop, B.getInt64(0));
  B.CreateRet(Pick);
  return F;
}

// The goroutine's entry: its home slot if it owns that, else the slow path.
static Value *ownEntry(IRBuilder<> &B, Module &M) {
  Value *G = B.CreatePtrToInt(tlsG(B), B.getInt64Ty());
  Value *Home = homeIndex(B, G);
  Value *HomeE = entryAt(B, dynTable(M), Home);
  Function *F = B.GetInsertBlock()->getParent();
  BasicBlock *Cur = B.GetInsertBlock();
  BasicBlock *Slow = BasicBlock::Create(M.getContext(), "claim", F);
  BasicBlock *Join = BasicBlock::Create(M.getContext(), "entry.ok", F);
  B.CreateCondBr(B.CreateICmpEQ(loadOwner(B, HomeE), G), Join, Slow);
  B.SetInsertPoint(Slow);
  Value *Claimed = B.CreateCall(dynClaim(M), {G, Home});
  B.CreateBr(Join);
  B.SetInsertPoint(Join);
  PHINode *E = B.CreatePHI(B.getPtrTy(), 2, "entry");
  E->addIncoming(HomeE, Cur);
  E->addIncoming(Claimed, Slow);
  return E;
}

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
  Value *Depth = B.CreateSub(tlsGWord(B, 8), B.CreatePtrToInt(Scope, I64));
  BasicBlock *Scan = BasicBlock::Create(C, "scan", F, Bump);
  BasicBlock *Probe = BasicBlock::Create(C, "probe", F, Bump);
  BasicBlock *Dead = BasicBlock::Create(C, "dead", F, Bump);
  BasicBlock *Push = BasicBlock::Create(C, "push", F, Bump);
  B.CreateBr(Scan);
  // Pop the headers of frames at this depth or deeper: they are dead.
  B.SetInsertPoint(Scan);
  Value *T = loadField(B, E, ETop);
  Value *HOff = B.CreateSub(T, B.getInt64(DynHeader));
  Value *H = B.CreateGEP(I8, Base, HOff);
  B.CreateCondBr(B.CreateICmpEQ(T, B.getInt64(0)), Push, Probe);
  B.SetInsertPoint(Probe);
  B.CreateCondBr(B.CreateICmpUGE(loadField(B, H, HDepth), Depth), Dead, Push);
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

// A mark is a header in its own entry's pool, below the cursor: a corrupt
// scope traps. Returns the entry.
static Value *checkMark(IRBuilder<> &B, Function *F, Value *Mark) {
  LLVMContext &C = F->getContext();
  Module &M = *F->getParent();
  BasicBlock *Corrupt = BasicBlock::Create(C, "corrupt", F);
  BasicBlock *InTab = BasicBlock::Create(C, "mark.entry", F);
  BasicBlock *Ok = BasicBlock::Create(C, "mark.ok", F);
  Value *E = B.CreateLoad(B.getPtrTy(), field(B, Mark, HEntry));
  Value *Tab = dynTable(M);
  Value *EOffset = B.CreateSub(B.CreatePtrToInt(E, B.getInt64Ty()),
                               B.CreatePtrToInt(Tab, B.getInt64Ty()));
  Value *EOk = B.CreateAnd(B.CreateICmpULT(EOffset, B.getInt64(DynTabSize * DynEntry)),
                           B.CreateICmpEQ(B.CreateAnd(EOffset, B.getInt64(DynEntry - 1)),
                                          B.getInt64(0)));
  B.CreateCondBr(EOk, InTab, Corrupt);
  B.SetInsertPoint(InTab);
  Value *MarkOff = B.CreateSub(B.CreatePtrToInt(Mark, B.getInt64Ty()), loadField(B, E, EBase));
  B.CreateCondBr(B.CreateICmpULE(MarkOff, loadField(B, E, EOff)), Ok, Corrupt);
  B.SetInsertPoint(Corrupt);
  emitUptrFatal(B, M, "alloca pool watermark corrupt");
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
  StoreInst *Free = B.CreateStore(B.getInt64(0), field(B, E, EG));
  Free->setAtomic(AtomicOrdering::Release);
  Free->setAlignment(Align(8));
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
