//===- CEGptr.cpp - writes into Go memory take Go's write barrier ---------===//
//
// A gptr points into Go memory: the Go heap, or Go data/bss. While the
// collector marks, every pointer word written there must go through Go's
// write barrier: the deletion half shades the value being overwritten, the
// insertion half the value being written. C code knows neither when marking
// runs nor which words of a Go object are pointers, so every write the color
// pass proves targets Go memory becomes a call to an internal helper:
//
//   goc.gptr.store(slot, val)          a pointer store
//   goc.gptr.memmove(dst, src, n)      llvm.memcpy / llvm.memmove
//   goc.gptr.memset(dst, byte, n)      llvm.memset
//
// Each first reads runtime.writeBarrier (its first byte is `enabled` in every
// supported release). Clear, it is an ordinary store or copy. Set, the helper
// uses only runtime entry points Go keeps for code outside the runtime
// (go.dev/issue/67401: the linker refuses any other runtime symbol an
// assembler object names), called through __go_extern stubs this pass
// declares:
//
//   sync/atomic.StorePointer(slot, val)  the public API: the barrier for one
//                                        pointer word, then the store
//   runtime.memclrHasPointers(p, n)      the deletion barrier for every
//                                        pointer word of [p, p+n), chosen by
//                                        the destination's own heap (or
//                                        data/bss) bitmap, then zeroes it
//
// memset is memclrHasPointers, then the fill (the new bytes are not
// pointers). memmove copies through a 512-byte stack buffer, chunk by chunk
// in memmove's direction: clear the chunk (shades the old pointers), write
// it, clear it again (shades the new pointers, still only the words that are
// pointer slots), write it again. Pointer-free memory such as a []byte
// backing array costs a bitmap lookup per chunk. Only whole aligned words can
// be pointer slots; the bytes before and after them are copied plainly. Every
// aligned word is written with one aligned store, as Go's memmove does, so a
// concurrent marker never reads half a pointer.
//
// A check of the flag, the barrier and the write must not be split by a
// collection phase change, and a C body is asynchronously preemptible. The
// helpers carry "goc-nopreempt": the tables writer marks the whole function
// an unsafe point, as the Go compiler does for the runtime and for nosplit
// functions (both callees are nosplit runtime code). The helpers are noinline
// (inlined, the body would lose that property) and "no-builtins" (loop idiom
// recognition would turn the copy loops back into a preemptible memmove call).
//
//===----------------------------------------------------------------------===//

#include "Goc/Internal/ColorEscape.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/xxhash.h"

using namespace llvm;

namespace goc::ce {

// Append {F, Text} to llvm.global.annotations, as clang does for
// __go_extern, so the backend emits the C -> Go stub.
void annotateFunction(Module &M, Function *F, StringRef Text,
                      StringRef StrName) {
  LLVMContext &C = M.getContext();
  Type *Ptr = PointerType::getUnqual(C);
  Constant *Str = ConstantDataArray::getString(C, Text);
  auto *SG = new GlobalVariable(M, Str->getType(), true,
                                GlobalValue::PrivateLinkage, Str, StrName);
  SG->setUnnamedAddr(GlobalValue::UnnamedAddr::Global);
  SG->setSection("llvm.metadata");
  auto *I32 = Type::getInt32Ty(C);
  StructType *ST = StructType::get(C, {Ptr, Ptr, Ptr, I32, Ptr});
  std::vector<Constant *> Elems;
  GlobalVariable *Old = M.getNamedGlobal("llvm.global.annotations");
  if (Old) {
    if (auto *CA = dyn_cast<ConstantArray>(Old->getInitializer())) {
      ST = cast<StructType>(CA->getType()->getElementType());
      for (unsigned I = 0, E = CA->getNumOperands(); I != E; ++I)
        Elems.push_back(CA->getOperand(I));
    }
    Old->setName("");
  }
  SmallVector<Constant *, 5> Fields{F, SG, SG, ConstantInt::get(I32, 0)};
  for (unsigned I = 4; I < ST->getNumElements(); ++I)
    Fields.push_back(Constant::getNullValue(ST->getElementType(I)));
  Elems.push_back(ConstantStruct::get(ST, Fields));
  auto *AT = ArrayType::get(ST, Elems.size());
  auto *G = new GlobalVariable(M, AT, false, GlobalValue::AppendingLinkage,
                               ConstantArray::get(AT, Elems),
                               "llvm.global.annotations");
  G->setSection("llvm.metadata");
  if (Old)
    Old->eraseFromParent();
}

namespace {

struct GoWrites {
  Module &M;
  LLVMContext &C;
  Type *I8, *I64, *Ptr, *Void;
  Function *StoreStub = nullptr, *ClearStub = nullptr;
  Function *Store = nullptr, *Move = nullptr, *Set = nullptr;
  static constexpr uint64_t Chunk = 512;

  explicit GoWrites(Module &M)
      : M(M), C(M.getContext()), I8(Type::getInt8Ty(C)),
        I64(Type::getInt64Ty(C)), Ptr(PointerType::getUnqual(C)),
        Void(Type::getVoidTy(C)) {}

  Constant *i64(uint64_t V) { return ConstantInt::get(I64, V); }

  GlobalVariable *wbFlag() {
    if (GlobalVariable *G = M.getNamedGlobal("runtime.writeBarrier"))
      return G;
    auto *G = new GlobalVariable(M, I8, false, GlobalValue::ExternalLinkage,
                                 nullptr, "runtime.writeBarrier");
    G->setDSOLocal(true); // a direct reference: the converter names the Go symbol
    return G;
  }

  // A stub's C name is per translation unit: two C files of one Go package
  // each define their own.
  Function *stub(StringRef Base, FunctionType *FT, StringRef GoSym, StringRef Desc) {
    uint64_t H = xxh3_64bits(M.getSourceFileName());
    std::string Name = (Base + "_" + utohexstr(H, /*LowerCase=*/true)).str();
    if (Function *F = M.getFunction(Name))
      return F;
    Function *F = Function::Create(FT, GlobalValue::ExternalLinkage, Name, M);
    F->setDSOLocal(true);
    annotateFunction(M, F, ("goc.attr.go_extern:" + GoSym + Desc).str(),
                     "goc.wb.ann");
    return F;
  }
  Function *storeStub() {
    if (!StoreStub)
      StoreStub = stub("goc_wb_store", FunctionType::get(Void, {Ptr, Ptr}, false),
                       "sync/atomic.StorePointer", "|v|p|p");
    return StoreStub;
  }
  Function *clearStub() {
    if (!ClearStub)
      ClearStub = stub("goc_wb_clear", FunctionType::get(Void, {I64, I64}, false),
                       "runtime.memclrHasPointers", "|v|i64|i64");
    return ClearStub;
  }

  Function *helper(StringRef Name, ArrayRef<Type *> Params) {
    auto *F = Function::Create(FunctionType::get(Void, Params, false),
                               GlobalValue::InternalLinkage, Name, M);
    F->addFnAttr(Attribute::NoInline);
    F->addFnAttr(Attribute::NoUnwind);
    F->addFnAttr("goc-nopreempt");
    F->addFnAttr("no-builtins");
    // Code generation as for the C functions of this TU: the target features
    // (arm64 reserves x28 for g), the frame pointer, no red zone.
    F->addFnAttr("frame-pointer", "all");
    F->addFnAttr(Attribute::NoRedZone);
    for (Function &Other : M)
      if (!Other.isDeclaration() && Other.hasFnAttribute("target-features")) {
        for (const char *K : {"target-cpu", "target-features", "tune-cpu", "frame-pointer"})
          if (Other.hasFnAttribute(K))
            F->addFnAttr(Other.getFnAttribute(K));
        break;
      }
    return F;
  }

  Value *wbEnabled(IRBuilder<> &B) {
    LoadInst *L = B.CreateLoad(I8, wbFlag(), "wb");
    L->setVolatile(true);
    return B.CreateICmpNE(L, ConstantInt::get(I8, 0), "wb.on");
  }

  // A loop over an i64 induction value from Start: while Cond(I), run
  // Body(I), which returns the next value (null: I + Step). The builder ends
  // in the exit block; returns the final value.
  template <typename CondFn, typename BodyFn>
  Value *loop(IRBuilder<> &B, Value *Start, int64_t Step, CondFn Cond,
              BodyFn Body, const Twine &Name) {
    Function *F = B.GetInsertBlock()->getParent();
    BasicBlock *Pre = B.GetInsertBlock();
    BasicBlock *Head = BasicBlock::Create(C, Name + ".head", F);
    BasicBlock *Loop = BasicBlock::Create(C, Name + ".body", F);
    BasicBlock *Exit = BasicBlock::Create(C, Name + ".exit", F);
    B.CreateBr(Head);
    B.SetInsertPoint(Head);
    PHINode *I = B.CreatePHI(I64, 2, Name + ".i");
    I->addIncoming(Start, Pre);
    B.CreateCondBr(Cond(B, I), Loop, Exit);
    B.SetInsertPoint(Loop);
    Value *Next = Body(B, I);
    if (!Next)
      Next = B.CreateAdd(I, ConstantInt::get(I64, Step));
    I->addIncoming(Next, B.GetInsertBlock());
    B.CreateBr(Head);
    B.SetInsertPoint(Exit);
    return I;
  }

  Value *at(IRBuilder<> &B, Value *Base, Value *Off) {
    return B.CreateGEP(I8, Base, Off);
  }

  // Copy N bytes from Src to Dst in one direction (memmove semantics when
  // the ranges overlap and Forward matches): bytes up to an aligned Dst
  // word, whole words (one aligned store each), the rest as bytes.
  void copyRange(IRBuilder<> &B, Value *Dst, Value *Src, Value *N, bool Forward,
                 StringRef Name) {
    Value *D = B.CreatePtrToInt(Dst, I64);
    auto unaligned = [&](IRBuilder<> &L, Value *I) {
      return L.CreateICmpNE(L.CreateAnd(L.CreateAdd(D, I), 7), i64(0));
    };
    auto byteAt = [&](IRBuilder<> &L, Value *I) {
      L.CreateStore(L.CreateLoad(I8, at(L, Src, I)), at(L, Dst, I));
    };
    auto wordAt = [&](IRBuilder<> &L, Value *I) {
      L.CreateAlignedStore(L.CreateAlignedLoad(I64, at(L, Src, I), Align(1)),
                           at(L, Dst, I), Align(8));
    };
    if (Forward) {
      Value *I = loop(
          B, i64(0), 1,
          [&](IRBuilder<> &L, Value *I) {
            return L.CreateAnd(L.CreateICmpULT(I, N), unaligned(L, I));
          },
          [&](IRBuilder<> &L, Value *I) -> Value * { byteAt(L, I); return nullptr; },
          Name + ".head");
      I = loop(
          B, I, 8,
          [&](IRBuilder<> &L, Value *I) { return L.CreateICmpULE(L.CreateAdd(I, i64(8)), N); },
          [&](IRBuilder<> &L, Value *I) -> Value * { wordAt(L, I); return nullptr; },
          Name + ".word");
      loop(
          B, I, 1, [&](IRBuilder<> &L, Value *I) { return L.CreateICmpULT(I, N); },
          [&](IRBuilder<> &L, Value *I) -> Value * { byteAt(L, I); return nullptr; },
          Name + ".tail");
      return;
    }
    // Backward: J counts down from N; each step copies the unit below J.
    Value *J = loop(
        B, N, -1,
        [&](IRBuilder<> &L, Value *J) {
          return L.CreateAnd(L.CreateICmpNE(J, i64(0)), unaligned(L, J));
        },
        [&](IRBuilder<> &L, Value *J) -> Value * {
          Value *K = L.CreateSub(J, i64(1));
          byteAt(L, K);
          return K;
        },
        Name + ".tail");
    J = loop(
        B, J, -8, [&](IRBuilder<> &L, Value *J) { return L.CreateICmpUGE(J, i64(8)); },
        [&](IRBuilder<> &L, Value *J) -> Value * {
          Value *K = L.CreateSub(J, i64(8));
          wordAt(L, K);
          return K;
        },
        Name + ".word");
    loop(
        B, J, -1, [&](IRBuilder<> &L, Value *J) { return L.CreateICmpNE(J, i64(0)); },
        [&](IRBuilder<> &L, Value *J) -> Value * {
          Value *K = L.CreateSub(J, i64(1));
          byteAt(L, K);
          return K;
        },
        Name + ".head");
  }

  // goc.gptr.store(slot, val). An unaligned word is never one of Go's
  // pointer slots (and StorePointer's atomic store would fault on it).
  Function *store() {
    if (Store)
      return Store;
    Store = helper("goc.gptr.store", {Ptr, Ptr});
    Argument *Slot = Store->getArg(0), *Val = Store->getArg(1);
    BasicBlock *Entry = BasicBlock::Create(C, "entry", Store);
    BasicBlock *Barrier = BasicBlock::Create(C, "barrier", Store);
    BasicBlock *Plain = BasicBlock::Create(C, "plain", Store);
    IRBuilder<> B(Entry);
    Value *Aligned = B.CreateICmpEQ(
        B.CreateAnd(B.CreatePtrToInt(Slot, I64), 7), i64(0));
    B.CreateCondBr(B.CreateAnd(wbEnabled(B), Aligned), Barrier, Plain);
    B.SetInsertPoint(Barrier);
    B.CreateCall(storeStub(), {Slot, Val});
    B.CreateRetVoid();
    B.SetInsertPoint(Plain);
    B.CreateAlignedStore(Val, Slot, Align(1));
    B.CreateRetVoid();
    return Store;
  }

  // goc.gptr.memmove(dst, src, n).
  Function *memmove() {
    if (Move)
      return Move;
    Move = helper("goc.gptr.memmove", {Ptr, Ptr, I64});
    Argument *Dst = Move->getArg(0), *Src = Move->getArg(1), *N = Move->getArg(2);
    BasicBlock *Entry = BasicBlock::Create(C, "entry", Move);
    BasicBlock *Fast = BasicBlock::Create(C, "fast", Move);
    BasicBlock *FastF = BasicBlock::Create(C, "fast.fwd", Move);
    BasicBlock *FastB = BasicBlock::Create(C, "fast.bwd", Move);
    BasicBlock *Slow = BasicBlock::Create(C, "barrier", Move);
    BasicBlock *SlowF = BasicBlock::Create(C, "barrier.fwd", Move);
    BasicBlock *SlowB = BasicBlock::Create(C, "barrier.bwd", Move);
    BasicBlock *Ret = BasicBlock::Create(C, "ret", Move);
    IRBuilder<> B(Entry);
    AllocaInst *Tmp = B.CreateAlloca(ArrayType::get(I8, Chunk), nullptr, "chunk");
    Tmp->setAlignment(Align(8));
    Value *D = B.CreatePtrToInt(Dst, I64, "d");
    Value *S = B.CreatePtrToInt(Src, I64, "s");
    // Forward unless dst starts inside (src, src+n).
    Value *Fwd = B.CreateICmpUGE(B.CreateSub(D, S), N, "fwd");
    // The aligned words [a, e): the only ones that can be pointer slots.
    Value *A = B.CreateAnd(B.CreateAdd(D, i64(7)), -8, "a");
    Value *E = B.CreateAnd(B.CreateAdd(D, N), -8, "e");
    Value *Words = B.CreateICmpULT(A, E);
    B.CreateCondBr(B.CreateAnd(wbEnabled(B), Words), Slow, Fast);

    B.SetInsertPoint(Fast);
    B.CreateCondBr(Fwd, FastF, FastB);
    B.SetInsertPoint(FastF);
    copyRange(B, Dst, Src, N, true, "fast.fwd");
    B.CreateBr(Ret);
    B.SetInsertPoint(FastB);
    copyRange(B, Dst, Src, N, false, "fast.bwd");
    B.CreateBr(Ret);

    B.SetInsertPoint(Slow);
    Value *Head = B.CreateSub(A, D, "head");
    Value *TailOff = B.CreateSub(E, D, "tail.off");
    Value *Tail = B.CreateSub(B.CreateAdd(D, N), E, "tail");
    B.CreateCondBr(Fwd, SlowF, SlowB);
    // One chunk at dst offset Off, K bytes (both multiples of 8 from a).
    auto chunk = [&](IRBuilder<> &L, Value *Off, Value *K, bool Forward) {
      Value *W = at(L, Dst, Off);
      Value *WI = L.CreatePtrToInt(W, I64);
      copyRange(L, Tmp, at(L, Src, Off), K, true, "load");
      for (int Pass = 0; Pass < 2; ++Pass) {
        L.CreateCall(clearStub(), {WI, K});
        copyRange(L, W, Tmp, K, Forward, Pass ? "write2" : "write1");
      }
    };
    B.SetInsertPoint(SlowF);
    copyRange(B, Dst, Src, Head, true, "slow.head");
    loop(
        B, Head, 0, [&](IRBuilder<> &L, Value *Off) { return L.CreateICmpULT(Off, TailOff); },
        [&](IRBuilder<> &L, Value *Off) -> Value * {
          Value *Rest = L.CreateSub(TailOff, Off);
          Value *K = L.CreateSelect(L.CreateICmpULT(Rest, i64(Chunk)), Rest, i64(Chunk));
          chunk(L, Off, K, true);
          return L.CreateAdd(Off, K);
        },
        "slow.fwd");
    copyRange(B, at(B, Dst, TailOff), at(B, Src, TailOff), Tail, true, "slow.tail");
    B.CreateBr(Ret);

    B.SetInsertPoint(SlowB);
    copyRange(B, at(B, Dst, TailOff), at(B, Src, TailOff), Tail, false, "slow.tail");
    loop(
        B, TailOff, 0, [&](IRBuilder<> &L, Value *End) { return L.CreateICmpUGT(End, Head); },
        [&](IRBuilder<> &L, Value *End) -> Value * {
          Value *Rest = L.CreateSub(End, Head);
          Value *K = L.CreateSelect(L.CreateICmpULT(Rest, i64(Chunk)), Rest, i64(Chunk));
          Value *Off = L.CreateSub(End, K);
          chunk(L, Off, K, false);
          return Off;
        },
        "slow.bwd");
    copyRange(B, Dst, Src, Head, false, "slow.head");
    B.CreateBr(Ret);

    B.SetInsertPoint(Ret);
    B.CreateRetVoid();
    return Move;
  }

  // goc.gptr.memset(dst, byte, n): the deletion barrier (the new bytes are
  // not pointers), then the fill.
  Function *memset() {
    if (Set)
      return Set;
    Set = helper("goc.gptr.memset", {Ptr, I8, I64});
    Argument *Dst = Set->getArg(0), *Byte = Set->getArg(1), *N = Set->getArg(2);
    BasicBlock *Entry = BasicBlock::Create(C, "entry", Set);
    BasicBlock *Barrier = BasicBlock::Create(C, "barrier", Set);
    BasicBlock *Fill = BasicBlock::Create(C, "fill", Set);
    IRBuilder<> B(Entry);
    Value *D = B.CreatePtrToInt(Dst, I64, "d");
    Value *A = B.CreateAnd(B.CreateAdd(D, i64(7)), -8, "a");
    Value *E = B.CreateAnd(B.CreateAdd(D, N), -8, "e");
    B.CreateCondBr(B.CreateAnd(wbEnabled(B), B.CreateICmpULT(A, E)), Barrier, Fill);
    B.SetInsertPoint(Barrier);
    B.CreateCall(clearStub(), {A, B.CreateSub(E, A)});
    B.CreateBr(Fill);
    B.SetInsertPoint(Fill);
    Value *Word = B.CreateMul(B.CreateZExt(Byte, I64), i64(0x0101010101010101ULL), "splat");
    auto unaligned = [&](IRBuilder<> &L, Value *I) {
      return L.CreateICmpNE(L.CreateAnd(L.CreateAdd(D, I), 7), i64(0));
    };
    Value *I = loop(
        B, i64(0), 1,
        [&](IRBuilder<> &L, Value *I) {
          return L.CreateAnd(L.CreateICmpULT(I, N), unaligned(L, I));
        },
        [&](IRBuilder<> &L, Value *I) -> Value * {
          L.CreateStore(Byte, at(L, Dst, I));
          return nullptr;
        },
        "set.head");
    I = loop(
        B, I, 8,
        [&](IRBuilder<> &L, Value *I) { return L.CreateICmpULE(L.CreateAdd(I, i64(8)), N); },
        [&](IRBuilder<> &L, Value *I) -> Value * {
          L.CreateAlignedStore(Word, at(L, Dst, I), Align(8));
          return nullptr;
        },
        "set.word");
    loop(
        B, I, 1, [&](IRBuilder<> &L, Value *I) { return L.CreateICmpULT(I, N); },
        [&](IRBuilder<> &L, Value *I) -> Value * {
          L.CreateStore(Byte, at(L, Dst, I));
          return nullptr;
        },
        "set.tail");
    B.CreateRetVoid();
    return Set;
  }
};

} // namespace

unsigned lowerGoMemoryWrites(Module &M, ColorEscapeState &S) {
  // An atomic write cannot take the barrier. Clang lowers an atomic pointer
  // store to an integer one, so a gptr field is recognized by its
  // annotation; an atomic integer in Go memory (a counter) is fine.
  auto atomicPointer = [&](Value *Val, Value *Addr) {
    return goHeapAddress(Addr, S) &&
           (Val->getType()->isPointerTy() ||
            fieldAnnotationColor(Addr) == Color::GPtr);
  };
  const char *AtomicMsg = "an atomic pointer update of Go memory (a gptr "
                          "target) is not supported: store it with a plain "
                          "assignment";
  SmallVector<Instruction *, 32> Work;
  for (Function &F : M) {
    if (F.isDeclaration())
      continue;
    for (Instruction &I : instructions(F)) {
      if (auto *SI = dyn_cast<StoreInst>(&I)) {
        if (SI->isAtomic()) {
          if (atomicPointer(SI->getValueOperand(), SI->getPointerOperand()))
            S.error(&I, AtomicMsg);
        } else if (SI->getValueOperand()->getType()->isPointerTy() &&
                   goHeapAddress(SI->getPointerOperand(), S)) {
          Work.push_back(SI);
        }
      } else if (auto *MI = dyn_cast<MemIntrinsic>(&I)) {
        if (goHeapAddress(MI->getRawDest(), S))
          Work.push_back(MI);
      } else if (auto *RMW = dyn_cast<AtomicRMWInst>(&I)) {
        if (atomicPointer(RMW->getValOperand(), RMW->getPointerOperand()))
          S.error(&I, AtomicMsg);
      } else if (auto *CX = dyn_cast<AtomicCmpXchgInst>(&I)) {
        if (atomicPointer(CX->getNewValOperand(), CX->getPointerOperand()))
          S.error(&I, AtomicMsg);
      }
    }
  }
  if (Work.empty())
    return 0;

  GoWrites G(M);
  unsigned N = 0;
  for (Instruction *I : Work) {
    IRBuilder<> B(I);
    if (auto *SI = dyn_cast<StoreInst>(I)) {
      B.CreateCall(G.store(), {SI->getPointerOperand(), SI->getValueOperand()});
    } else if (auto *MT = dyn_cast<MemTransferInst>(I)) {
      B.CreateCall(G.memmove(), {MT->getRawDest(), MT->getRawSource(),
                                 B.CreateZExtOrTrunc(MT->getLength(), G.I64)});
    } else if (auto *MS = dyn_cast<MemSetInst>(I)) {
      B.CreateCall(G.memset(), {MS->getRawDest(), MS->getValue(),
                                B.CreateZExtOrTrunc(MS->getLength(), G.I64)});
    } else {
      continue; // llvm.memset.pattern and friends: not emitted by clang for C
    }
    I->eraseFromParent();
    ++N;
  }
  return N;
}

} // namespace goc::ce
