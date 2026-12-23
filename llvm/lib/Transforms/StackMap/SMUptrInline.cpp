//===- SMUptrInline.cpp - inline uptr helpers, block naming ----------===//

#include "Goc/Internal/StackMap.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/TargetParser/Triple.h"
#include "llvm/Transforms/Utils/Cloning.h"

using namespace llvm;

// --fast-stack-alloca of the driver: goc_dynalloc bumps the process-wide pool.
static cl::opt<bool> GocFastStackAlloca(
    "goc-fast-stack-alloca",
    cl::desc("goc-uptr-inline: goc_dynalloc bumps a per-goroutine segmented pool "
             "(single goroutine only) instead of malloc/free per call"));

// The target GOOS: every target compiles with a Linux triple (the converter
// reads ELF), so the one OS-specific helper, goc.uptr.fatal's write(2),
// learns darwin from the driver.
static cl::opt<std::string> GocGoos("goc-goos", cl::init("linux"),
                                    cl::desc("goc-uptr-inline: target GOOS (linux, darwin)"));

namespace goc::sm {

// Runs before O3 (and at O0: there is no runtime TU to call into). Every
// uptr / stack-bound / dynamic-alloca helper that C code or goc-color-escape
// can call gets an internal alwaysinline body here, so a goc object never
// references an out-of-line helper. Call-bearing functions may inline. Maps
// are recorded on the merged frame afterwards. A stack-pointer argument kept
// in a callee-saved register, and a local that stores &s->token, are
// reanchored / tagged so copystack adjusts them. Source noinline is left
// untouched.
//
// g is invariant for the goroutine. The FS:-8 / x28 read is readnone, and
// localizeTlsG (in goc-stackmap, after O3) reads it again near each use.
// stack.lo and stack.hi change only inside a call. The morestack prologue
// that writes them is inserted after this IR, so a call O3 proved readonly
// can still move the stack. Those loads stay volatile.
// The module's target triple says which goroutine-g convention applies.
bool gocArchArm64(const Module &M) { return Triple(M.getTargetTriple()).isAArch64(); }

Value *tlsG(IRBuilder<> &B) {
  FunctionType *FT = FunctionType::get(B.getInt64Ty(), false);
  // arm64 keeps g in x28 (llc -mattr=+reserve-x28). amd64 reads FS:-8.
  const char *Asm = gocArchArm64(*B.GetInsertBlock()->getModule()) ? "mov $0, x28"
                                                                   : "movq %fs:-8, $0";
  InlineAsm *IA = InlineAsm::get(FT, Asm, "=r", /*hasSideEffects=*/false);
  CallInst *C = B.CreateCall(IA);
  // g does not change for the life of the goroutine, and FS/x28 is not
  // LLVM memory. readnone + willreturn is what lets O3 treat the read as a
  // pure value (nounwind alone still counts as a side effect).
  C->setDoesNotAccessMemory();
  C->setDoesNotThrow();
  C->addFnAttr(Attribute::WillReturn);
  return B.CreateIntToPtr(C, B.getPtrTy());
}

Value *tlsGWord(IRBuilder<> &B, uint64_t Off) {
  Value *G = tlsG(B);
  // g.stack.lo is at g+0, g.stack.hi at g+8 (stackguard0 at g+16).
  LoadInst *L = B.CreateLoad(
      B.getInt64Ty(), B.CreateGEP(B.getInt8Ty(), G, B.getInt64(Off)));
  L->setVolatile(true);
  return L;
}

// goc.uptr.fatal(msg, len): write(2, msg, len), then trap. Freestanding: no
// libc, and the message must survive a trap that the Go traceback cannot
// attribute. One cold internal copy per module.
Function *uptrFatal(Module &M) {
  if (Function *F = M.getFunction("goc.uptr.fatal"))
    return F;
  LLVMContext &C = M.getContext();
  auto *I64 = Type::getInt64Ty(C);
  auto *Ptr = PointerType::getUnqual(C);
  auto *FT = FunctionType::get(Type::getVoidTy(C), {Ptr, I64}, false);
  auto *F = Function::Create(FT, GlobalValue::InternalLinkage, "goc.uptr.fatal", M);
  F->setDoesNotReturn();
  F->setDoesNotThrow();
  F->addFnAttr(Attribute::NoInline);
  F->addFnAttr(Attribute::Cold);
  IRBuilder<> B(BasicBlock::Create(C, "entry", F));
  auto *AFT = FunctionType::get(I64, {I64, I64, Ptr, I64}, false);
  InlineAsm *IA;
  uint64_t Write = 1;
  if (gocArchArm64(M) && GocGoos == "darwin") {
    // Darwin arm64: write is BSD syscall 4 (x16), svc #0x80; the carry flag
    // reports an error.
    Write = 4;
    IA = InlineAsm::get(AFT, "svc #0x80", "={x0},{x16},{x0},{x1},{x2},~{memory},~{cc}",
                        /*hasSideEffects=*/true);
  } else if (gocArchArm64(M)) {
    // Linux arm64 write is syscall 64 (x8).
    Write = 64;
    IA = InlineAsm::get(AFT, "svc #0", "={x0},{x8},{x0},{x1},{x2},~{memory}",
                        /*hasSideEffects=*/true);
  } else
    // Linux amd64 write is syscall 1; the kernel clobbers rcx and r11.
    IA = InlineAsm::get(AFT, "syscall",
                        "={rax},{rax},{rdi},{rsi},{rdx},~{rcx},~{r11},~{memory},"
                        "~{dirflag},~{fpsr},~{flags}",
                        /*hasSideEffects=*/true);
  B.CreateCall(IA, {B.getInt64(Write), B.getInt64(2),
                    F->getArg(0), F->getArg(1)});
  B.CreateCall(Intrinsic::getDeclaration(&M, Intrinsic::trap));
  B.CreateUnreachable();
  return F;
}

// mmap(NULL, Len, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANON, -1, 0) as a
// raw system call, like goc.uptr.fatal's write; MAP_NORESERVE on Linux, so
// address space that is never touched is not charged under strict
// overcommit. Returns the address, or a value >= -4096 on failure (Darwin
// reports errors in the carry flag; the csinv turns that into -1).
Value *emitRawMmap(IRBuilder<> &B, Module &M, Value *Len) {
  auto *I64 = B.getInt64Ty();
  auto *FT = FunctionType::get(I64, {I64, I64, I64, I64, I64, I64, I64}, false);
  InlineAsm *IA;
  uint64_t Nr, Flags = 0x4022;
  if (gocArchArm64(M) && GocGoos == "darwin") {
    Nr = 197;
    Flags = 0x1002;
    IA = InlineAsm::get(FT, "svc #0x80\n\tcsinv x0, x0, xzr, cc",
                        "={x0},{x16},{x0},{x1},{x2},{x3},{x4},{x5},~{memory},~{cc}",
                        /*hasSideEffects=*/true);
  } else if (gocArchArm64(M)) {
    Nr = 222;
    IA = InlineAsm::get(FT, "svc #0", "={x0},{x8},{x0},{x1},{x2},{x3},{x4},{x5},~{memory}",
                        /*hasSideEffects=*/true);
  } else {
    Nr = 9;
    IA = InlineAsm::get(FT, "syscall",
                        "={rax},{rax},{rdi},{rsi},{rdx},{r10},{r8},{r9},~{rcx},~{r11},"
                        "~{memory},~{dirflag},~{fpsr},~{flags}",
                        /*hasSideEffects=*/true);
  }
  return B.CreateCall(IA, {B.getInt64(Nr), B.getInt64(0), Len, B.getInt64(3),
                           B.getInt64(Flags), B.getInt64(~uint64_t{0}), B.getInt64(0)});
}

bool gocDarwin(const Module &M) { return gocArchArm64(M) && GocGoos == "darwin"; }

// A three-argument system call (munmap, madvise), raw like emitRawMmap.
// Nr is {linux/amd64, linux/arm64, darwin/arm64}. Returns the kernel's
// result (Darwin: -1 if the carry flag reports an error).
Value *emitRawSyscall3(IRBuilder<> &B, Module &M, RawNr Nr, Value *A0, Value *A1,
                       Value *A2) {
  auto *I64 = B.getInt64Ty();
  auto *FT = FunctionType::get(I64, {I64, I64, I64, I64}, false);
  InlineAsm *IA;
  uint64_t N;
  if (gocArchArm64(M) && GocGoos == "darwin") {
    N = Nr.Darwin;
    IA = InlineAsm::get(FT, "svc #0x80\n\tcsinv x0, x0, xzr, cc",
                        "={x0},{x16},{x0},{x1},{x2},~{memory},~{cc}",
                        /*hasSideEffects=*/true);
  } else if (gocArchArm64(M)) {
    N = Nr.Arm64;
    IA = InlineAsm::get(FT, "svc #0", "={x0},{x8},{x0},{x1},{x2},~{memory}",
                        /*hasSideEffects=*/true);
  } else {
    N = Nr.Amd64;
    IA = InlineAsm::get(FT, "syscall",
                        "={rax},{rax},{rdi},{rsi},{rdx},~{rcx},~{r11},~{memory},"
                        "~{dirflag},~{fpsr},~{flags}",
                        /*hasSideEffects=*/true);
  }
  return B.CreateCall(IA, {B.getInt64(N), A0, A1, A2});
}

void emitUptrFatal(IRBuilder<> &B, Module &M, const char *Msg) {
  std::string Text = std::string("goc FATAL uptr: ") + Msg + "\n";
  Value *Str = B.CreateGlobalString(Text, "goc.uptr.fatal.msg");
  B.CreateCall(uptrFatal(M), {Str, B.getInt64(Text.size())});
  B.CreateUnreachable();
}

Function *alwaysInlineUptr(Module &M, StringRef Name, FunctionType *FT) {
  if (Function *F = M.getFunction(Name))
    return F;
  auto *F = Function::Create(FT, GlobalValue::InternalLinkage, Name, M);
  F->addFnAttr(Attribute::AlwaysInline);
  F->setDoesNotThrow();
  return F;
}

Function *inlineStackBound(Module &M, StringRef Name, uint64_t Off) {
  auto *FT = FunctionType::get(Type::getInt64Ty(M.getContext()), false);
  Function *F = alwaysInlineUptr(M, Name, FT);
  if (!F->empty())
    return F;
  IRBuilder<> B(BasicBlock::Create(M.getContext(), "entry", F));
  B.CreateRet(tlsGWord(B, Off));
  return F;
}

// A stack-encoded uptr word (docs/design/runtime.md §4):
//   bit 63     1
//   bit 62     0: tagged with the owning goroutine; 1: untagged (the
//              explicit-hi API), the bits above 31 are all ones
//   bits 32-61 tag: a hash of the owning g's address
//   bits 0-31  the offset from that g's stack.hi, as an int32 (a Go stack
//              is at most 1 GiB)
// Decoding a tagged word on another goroutine is FATAL: the offset would
// otherwise be added to the wrong stack.hi.
static constexpr uint64_t UptrMSB = 1ULL << 63, UptrUntagged = 1ULL << 62;
static constexpr uint64_t UptrTagMask = (1ULL << 30) - 1;

// The current g's tag.
static Value *gTag(IRBuilder<> &B) {
  Value *G = B.CreatePtrToInt(tlsG(B), B.getInt64Ty());
  Value *H = B.CreateMul(B.CreateLShr(G, B.getInt64(4)), B.getInt64(0x9E3779B97F4A7C15ULL));
  return B.CreateLShr(H, B.getInt64(34));
}

// Off (abs - stack.hi) must be a negative int32: FATAL otherwise.
static void checkOffset(IRBuilder<> &B, Module &M, Value *Off, const char *Msg) {
  Function *F = B.GetInsertBlock()->getParent();
  LLVMContext &C = M.getContext();
  BasicBlock *Bad = BasicBlock::Create(C, "off.bad", F);
  BasicBlock *Ok = BasicBlock::Create(C, "off.ok", F);
  Value *Sext = B.CreateSExt(B.CreateTrunc(Off, B.getInt32Ty()), B.getInt64Ty());
  Value *Good = B.CreateAnd(B.CreateICmpEQ(Sext, Off), B.CreateICmpSLT(Off, B.getInt64(0)));
  B.CreateCondBr(Good, Ok, Bad);
  B.SetInsertPoint(Bad);
  emitUptrFatal(B, M, Msg);
  B.SetInsertPoint(Ok);
}

// The tagged word for a checked offset.
static Value *tagOffset(IRBuilder<> &B, Value *Off) {
  Value *Low = B.CreateAnd(Off, B.getInt64(0xFFFFFFFFULL));
  return B.CreateOr(B.CreateOr(Low, B.CreateShl(gTag(B), B.getInt64(32))), B.getInt64(UptrMSB));
}

// The address a stack-encoded word names, relative to Hi. With CheckOwner,
// a tagged word whose tag is not the current g's is FATAL.
static Value *decodeStackWord(IRBuilder<> &B, Module &M, Value *W, Value *Hi, bool CheckOwner) {
  if (CheckOwner) {
    Function *F = B.GetInsertBlock()->getParent();
    LLVMContext &C = M.getContext();
    BasicBlock *Bad = BasicBlock::Create(C, "owner.bad", F);
    BasicBlock *Ok = BasicBlock::Create(C, "owner.ok", F);
    Value *Untagged = B.CreateICmpNE(B.CreateAnd(W, B.getInt64(UptrUntagged)), B.getInt64(0));
    Value *Tag = B.CreateAnd(B.CreateLShr(W, B.getInt64(32)), B.getInt64(UptrTagMask));
    Value *Mine = B.CreateOr(Untagged, B.CreateICmpEQ(Tag, gTag(B)));
    B.CreateCondBr(Mine, Ok, Bad);
    B.SetInsertPoint(Bad);
    emitUptrFatal(B, M, "stack pointer used on a goroutine other than its owner "
                        "(docs/language.md 8.3)");
    B.SetInsertPoint(Ok);
  }
  Value *Off = B.CreateSExt(B.CreateTrunc(W, B.getInt32Ty()), B.getInt64Ty());
  return B.CreateIntToPtr(B.CreateAdd(Hi, Off), B.getPtrTy());
}

Function *inlineUptrDecode(Module &M) {
  LLVMContext &C = M.getContext();
  auto *Ptr = PointerType::getUnqual(C);
  auto *FT = FunctionType::get(Ptr, {Ptr}, false);
  Function *F = alwaysInlineUptr(M, "goc.inline.uptr.decode", FT);
  if (!F->empty())
    return F;
  BasicBlock *Entry = BasicBlock::Create(C, "entry", F);
  BasicBlock *Stack = BasicBlock::Create(C, "stack", F);
  BasicBlock *Join = BasicBlock::Create(C, "join", F);
  IRBuilder<> B(Entry);
  Value *Arg = F->getArg(0);
  Value *W = B.CreatePtrToInt(Arg, B.getInt64Ty());
  Value *MSB = B.CreateAnd(W, ConstantInt::get(B.getInt64Ty(), 1ULL << 63));
  B.CreateCondBr(B.CreateICmpNE(MSB, B.getInt64(0)), Stack, Join);
  B.SetInsertPoint(Stack);
  Value *Abs = decodeStackWord(B, M, W, tlsGWord(B, 8), /*CheckOwner=*/true);
  BasicBlock *StackEnd = B.GetInsertBlock();
  B.CreateBr(Join);
  B.SetInsertPoint(Join);
  PHINode *Phi = B.CreatePHI(Ptr, 2);
  Phi->addIncoming(Arg, Entry);
  Phi->addIncoming(Abs, StackEnd);
  B.CreateRet(Phi);
  return F;
}

Function *inlineUptrFromPtr(Module &M) {
  LLVMContext &C = M.getContext();
  auto *Ptr = PointerType::getUnqual(C);
  auto *FT = FunctionType::get(Ptr, {Ptr}, false);
  Function *F = alwaysInlineUptr(M, "goc.inline.uptr.from_ptr", FT);
  if (!F->empty())
    return F;
  BasicBlock *Entry = BasicBlock::Create(C, "entry", F);
  BasicBlock *Check = BasicBlock::Create(C, "check", F);
  BasicBlock *Encode = BasicBlock::Create(C, "encode", F);
  BasicBlock *Pass = BasicBlock::Create(C, "cptr", F);
  IRBuilder<> B(Entry);
  Value *Arg = F->getArg(0);
  Value *W = B.CreatePtrToInt(Arg, B.getInt64Ty());
  B.CreateCondBr(B.CreateICmpEQ(W, B.getInt64(0)), Pass, Check);
  B.SetInsertPoint(Check);
  Value *Lo = tlsGWord(B, 0);
  Value *Hi = tlsGWord(B, 8);
  Value *In = B.CreateAnd(B.CreateICmpNE(Lo, B.getInt64(0)),
                          B.CreateICmpNE(Hi, B.getInt64(0)));
  In = B.CreateAnd(In, B.CreateICmpUGE(W, Lo));
  In = B.CreateAnd(In, B.CreateICmpULT(W, Hi));
  B.CreateCondBr(In, Encode, Pass);
  B.SetInsertPoint(Encode);
  Value *Off = B.CreateSub(W, Hi);
  checkOffset(B, M, Off, "goc_uptr_from_sptr: offset cleared MSB or exceeds 2 GiB");
  Value *Encoded = B.CreateIntToPtr(tagOffset(B, Off), Ptr);
  BasicBlock *EncodeEnd = B.GetInsertBlock();
  B.CreateBr(Pass);
  B.SetInsertPoint(Pass);
  PHINode *Phi = B.CreatePHI(Ptr, 2);
  Phi->addIncoming(Arg, Entry);
  Phi->addIncoming(Arg, Check);
  Phi->addIncoming(Encoded, EncodeEnd);
  B.CreateRet(Phi);
  return F;
}

Function *inlineUptrRequireCptr(Module &M) {
  LLVMContext &C = M.getContext();
  auto *Ptr = PointerType::getUnqual(C);
  auto *FT = FunctionType::get(Ptr, {Ptr}, false);
  Function *F = alwaysInlineUptr(M, "goc.inline.uptr.require_cptr", FT);
  if (!F->empty())
    return F;
  BasicBlock *Entry = BasicBlock::Create(C, "entry", F);
  BasicBlock *Bad = BasicBlock::Create(C, "bad", F);
  BasicBlock *Ok = BasicBlock::Create(C, "ok", F);
  IRBuilder<> B(Entry);
  Value *Arg = F->getArg(0);
  Value *W = B.CreatePtrToInt(Arg, B.getInt64Ty());
  Value *Lo = tlsGWord(B, 0);
  Value *Hi = tlsGWord(B, 8);
  Value *In = B.CreateAnd(B.CreateICmpNE(W, B.getInt64(0)),
                          B.CreateICmpNE(Lo, B.getInt64(0)));
  In = B.CreateAnd(In, B.CreateICmpNE(Hi, B.getInt64(0)));
  In = B.CreateAnd(In, B.CreateICmpUGE(W, Lo));
  In = B.CreateAnd(In, B.CreateICmpULT(W, Hi));
  B.CreateCondBr(In, Bad, Ok);
  B.SetInsertPoint(Bad);
  emitUptrFatal(B, M, "sptr cannot be returned as cptr");
  B.SetInsertPoint(Ok);
  B.CreateRet(Arg);
  return F;
}

// The explicit tag conversions of goc_uptr.h. The *_hi forms take stack.hi
// as an argument; the others read the current g. A wrong tag is fatal.
Function *inlineUptrConv(Module &M, UptrConv K, bool ExplicitHi) {
  static const char *const Names[] = {"from_cptr", "as_cptr", "from_sptr", "as_sptr"};
  static const char *const Msgs[] = {
      "goc_uptr_from_cptr: address has MSB set (not encodeable as cptr)",
      "goc_uptr_as_cptr: MSB set (expected absolute cptr encoding)",
      "goc_uptr_from_sptr: offset cleared MSB or exceeds 2 GiB (abs not below stack.hi?)",
      "goc_uptr_as_sptr: MSB clear (expected stack-offset encoding)"};
  unsigned I = static_cast<unsigned>(K);
  LLVMContext &C = M.getContext();
  auto *I64 = Type::getInt64Ty(C);
  auto *Ptr = PointerType::getUnqual(C);
  FunctionType *FT = ExplicitHi ? FunctionType::get(Ptr, {Ptr, I64}, false)
                                : FunctionType::get(Ptr, {Ptr}, false);
  std::string Name = std::string("goc.inline.uptr.") + Names[I] + (ExplicitHi ? "_hi" : "");
  Function *F = alwaysInlineUptr(M, Name, FT);
  if (!F->empty())
    return F;
  BasicBlock *Entry = BasicBlock::Create(C, "entry", F);
  BasicBlock *Bad = BasicBlock::Create(C, "bad", F);
  BasicBlock *Ok = BasicBlock::Create(C, "ok", F);
  IRBuilder<> B(Entry);
  Value *Arg = F->getArg(0);
  Value *W = B.CreatePtrToInt(Arg, I64);
  Value *MSB = ConstantInt::get(I64, 1ULL << 63);
  auto stackHi = [&]() -> Value * { return ExplicitHi ? F->getArg(1) : tlsGWord(B, 8); };
  auto msbSet = [&](Value *V) { return B.CreateICmpNE(B.CreateAnd(V, MSB), B.getInt64(0)); };
  Value *Result = Arg;
  switch (K) {
  case UptrConv::FromCptr:
  case UptrConv::AsCptr:
    // An absolute cptr word must have MSB clear.
    B.CreateCondBr(msbSet(W), Bad, Ok);
    B.SetInsertPoint(Ok);
    break;
  case UptrConv::FromSptr: {
    // Offset from stack.hi: a negative int32. The current-g form tags it
    // with the owner; the explicit-hi form names the stack itself and
    // stays untagged (bits 32-63 all ones).
    Value *Off = B.CreateSub(W, stackHi());
    B.CreateBr(Ok);
    B.SetInsertPoint(Ok);
    checkOffset(B, M, Off, Msgs[I]);
    Result = B.CreateIntToPtr(ExplicitHi ? Off : tagOffset(B, Off), Ptr);
    break;
  }
  case UptrConv::AsSptr:
    B.CreateCondBr(msbSet(W), Ok, Bad);
    B.SetInsertPoint(Ok);
    Result = decodeStackWord(B, M, W, stackHi(), /*CheckOwner=*/!ExplicitHi);
    break;
  }
  B.CreateRet(Result);
  B.SetInsertPoint(Bad);
  emitUptrFatal(B, M, Msgs[I]);
  return F;
}

// goc_check_stored(val, dest, msg, len), from --check-stack-stores: FATAL
// with msg if val lies in this goroutine's stack and dest does not.
static Function *inlineCheckStored(Module &M) {
  LLVMContext &C = M.getContext();
  auto *Ptr = PointerType::getUnqual(C);
  auto *I64 = Type::getInt64Ty(C);
  auto *FT = FunctionType::get(Type::getVoidTy(C), {Ptr, Ptr, Ptr, I64}, false);
  Function *F = alwaysInlineUptr(M, "goc.inline.check_stored", FT);
  if (!F->empty())
    return F;
  BasicBlock *Entry = BasicBlock::Create(C, "entry", F);
  BasicBlock *Bad = BasicBlock::Create(C, "bad", F);
  BasicBlock *Ok = BasicBlock::Create(C, "ok", F);
  IRBuilder<> B(Entry);
  Value *Lo = tlsGWord(B, 0);
  Value *Size = B.CreateSub(tlsGWord(B, 8), Lo);
  auto onStack = [&](Value *P) {
    return B.CreateICmpULT(B.CreateSub(B.CreatePtrToInt(P, I64), Lo), Size);
  };
  Value *In = onStack(F->getArg(0));
  B.CreateCondBr(B.CreateAnd(In, B.CreateNot(onStack(F->getArg(1)))), Bad, Ok);
  B.SetInsertPoint(Bad);
  B.CreateCall(uptrFatal(M), {F->getArg(2), F->getArg(3)});
  B.CreateUnreachable();
  B.SetInsertPoint(Ok);
  B.CreateRetVoid();
  return F;
}

bool fastStackAlloca() { return GocFastStackAlloca; }

Function *uptrHelperFor(Module &M, StringRef N) {
  if (N == "goc_stack_hi")
    return inlineStackBound(M, "goc.inline.stack_hi", 8);
  if (N == "goc_stack_lo")
    return inlineStackBound(M, "goc.inline.stack_lo", 0);
  if (N == "goc_uptr_decode")
    return inlineUptrDecode(M);
  if (N == "goc_uptr_from_ptr")
    return inlineUptrFromPtr(M);
  if (N == "goc_uptr_require_cptr")
    return inlineUptrRequireCptr(M);
  if (N == "goc_check_stored")
    return inlineCheckStored(M);
  static const struct {
    const char *Name;
    UptrConv K;
    bool Hi;
  } Convs[] = {
      {"goc_uptr_from_cptr", UptrConv::FromCptr, false},
      {"goc_uptr_from_cptr_hi", UptrConv::FromCptr, true},
      {"goc_uptr_as_cptr", UptrConv::AsCptr, false},
      {"goc_uptr_as_cptr_hi", UptrConv::AsCptr, true},
      {"goc_uptr_from_sptr", UptrConv::FromSptr, false},
      {"goc_uptr_from_sptr_hi", UptrConv::FromSptr, true},
      {"goc_uptr_as_sptr", UptrConv::AsSptr, false},
      {"goc_uptr_as_sptr_hi", UptrConv::AsSptr, true},
  };
  for (const auto &Cv : Convs)
    if (N == Cv.Name)
      return inlineUptrConv(M, Cv.K, Cv.Hi);
  // Shadow frames (CEShadow.cpp) always take the pool: a goc go program has
  // no malloc of its own.
  if (N == "goc_shadowalloc")
    return inlineDynAllocPool(M);
  if (N == "goc_shadowrelease")
    return inlineDynReleasePool(M);
  if (N == "goc_shadow_block")
    return shadowBlockFn(M);
  if (N == "goc_dynalloc")
    return fastStackAlloca() ? inlineDynAllocPool(M) : inlineDynAllocHeap(M);
  if (N == "goc_dynrelease")
    return fastStackAlloca() ? inlineDynReleasePool(M) : inlineDynReleaseHeap(M);
  if (N == "goc_dynsave")
    return fastStackAlloca() ? inlineDynSavePool(M) : inlineDynSaveHeap(M);
  if (N == "goc_dynrestore")
    return fastStackAlloca() ? inlineDynRestorePool(M) : inlineDynRestoreHeap(M);
  return nullptr;
}

bool rewriteUptrCall(CallInst *CI) {
  Function *Callee = CI->getCalledFunction();
  if (!Callee)
    return false;
  StringRef N = Callee->getName();
  Module &M = *CI->getModule();
  Function *Helper = uptrHelperFor(M, N);
  if (!Helper)
    return false;
  if (CI->arg_size() != Helper->arg_size())
    report_fatal_error(Twine("goc: call to ") + N + " has " + Twine(CI->arg_size()) +
                       " arguments; goc_uptr.h declares " + Twine(Helper->arg_size()));
  IRBuilder<> B(CI);
  SmallVector<Value *, 2> Args(CI->args());
  CallInst *New = B.CreateCall(Helper, Args);
  New->setCallingConv(CI->getCallingConv());
  New->setDebugLoc(CI->getDebugLoc());
  CI->replaceAllUsesWith(New);
  CI->eraseFromParent();
  // The check sits between the computation of an address and the store through
  // it. As a call (-O0 inlines nothing) it could move the stack there, with
  // the address in no slot that anyone corrects.
  if (Helper->getName() == "goc.inline.check_stored") {
    InlineFunctionInfo IFI;
    if (!InlineFunction(*New, IFI).isSuccess())
      report_fatal_error("goc: goc_check_stored was not inlined");
  }
  return true;
}

struct GocUptrInline : PassInfoMixin<GocUptrInline> {
  PreservedAnalyses run(Function &F, FunctionAnalysisManager &) {
    bool Changed = false;
    SmallVector<CallInst *, 16> calls;
    for (Instruction &I : instructions(F))
      if (auto *CI = dyn_cast<CallInst>(&I))
        calls.push_back(CI);
    for (CallInst *CI : calls)
      Changed |= rewriteUptrCall(CI);
    return Changed ? PreservedAnalyses::none() : PreservedAnalyses::all();
  }

  static bool isRequired() { return true; }
};

// Name every unnamed address-taken block. LLVM 19's .ll parser keys forward
// blockaddress references by ValID, whose ordering ignores the kind, so a
// numbered and a named target in one table can collapse into one entry
// (quickjs dispatch_table: OP_pow jumped to OP_or). Clang without value
// names leaves blocks numbered while the inliner names its ".exit" blocks;
// naming them all keeps the textual hand-off between tools exact.
struct GocNameBlocks : PassInfoMixin<GocNameBlocks> {
  PreservedAnalyses run(Function &F, FunctionAnalysisManager &) {
    unsigned n = 0;
    for (BasicBlock &BB : F)
      if (!BB.hasName() && BB.hasAddressTaken())
        BB.setName("goc.ba" + Twine(n++));
    return PreservedAnalyses::all();
  }
  static bool isRequired() { return true; }
};

void addGocUptrInline(FunctionPassManager &FPM) { FPM.addPass(GocUptrInline()); }
void addGocNameBlocks(FunctionPassManager &FPM) { FPM.addPass(GocNameBlocks()); }

} // namespace goc::sm
