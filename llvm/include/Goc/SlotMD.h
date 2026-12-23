//===- SlotMD.h - goc stack-slot metadata -----------------------*- C++ -*-===//
//
// The goc passes and goc-llc identify the stack slots they care about by
// metadata, never by IR value name: a Release (no-assertions) clang discards
// value names, and the IR must mean the same either way.
//
//   !goc.root !{!"spill" | !"anchor" | !"arganchor" | !"oldfp"}
//       on an alloca a goc pass created, naming its role. "oldfp" is the
//       i64 slot goc-reanchor adds for the x86 frame-address fix: the frame
//       pointer before a call, in no stack map.
//   !goc.slot !{i64 N}
//       a function-unique id of an alloca that a !goc.frame.words tag refers
//       to. The next free id is kept on the function as !goc.nextslot.
//   !goc.frame.words !{!"goc.frame.words", i64 N, i64 off...}
//       on a writer (or on the alloca itself): the 8-byte words at those
//       offsets of slot N hold pointers.
//
//===----------------------------------------------------------------------===//
#ifndef GOC_SLOTMD_H
#define GOC_SLOTMD_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Analysis/ValueTracking.h"
#include "llvm/IR/Argument.h"
#include "llvm/IR/Attributes.h"
#include "llvm/IR/CallingConv.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Metadata.h"
#include "llvm/IR/Module.h"
#include "llvm/TargetParser/Triple.h"

namespace goc {

inline void markRoot(llvm::AllocaInst *A, llvm::StringRef Kind) {
  llvm::LLVMContext &C = A->getContext();
  A->setMetadata("goc.root", llvm::MDNode::get(C, {llvm::MDString::get(C, Kind)}));
}

// The role a goc pass gave this alloca, or "" for a C variable.
inline llvm::StringRef rootKind(const llvm::Value *V) {
  auto *A = llvm::dyn_cast_or_null<llvm::AllocaInst>(V);
  if (!A)
    return "";
  const llvm::MDNode *N = A->getMetadata("goc.root");
  if (!N || N->getNumOperands() != 1)
    return "";
  auto *S = llvm::dyn_cast<llvm::MDString>(N->getOperand(0));
  return S ? S->getString() : "";
}

// A stack-map root slot of goc-stackmap/goc-reanchor: one pointer, adjusted
// by the stack copier, whose loads give a pointer the code may hold in a
// register (goc.spill.root, goc.anchor, goc.arganchor).
inline bool isCopiedRoot(const llvm::Value *V) {
  llvm::StringRef K = rootKind(V);
  return K == "spill" || K == "anchor" || K == "arganchor";
}

// The AArch64 general register (x0-x7) a C-convention argument arrives in,
// or -1 when that is not certain: an argument on the stack, in x8 (sret) or
// in a vector register, or anything after an argument this does not model
// (aggregates, byval, i128, vectors, nest/swift). goc-reanchor gives a
// pointer argument in such a register no arganchor slot, and
// GocA64FrameAddrFix treats the register as a possible frame address at
// entry instead; both must use this one rule.
inline int a64ArgXReg(const llvm::Argument &A) {
  const llvm::Function *F = A.getParent();
  if (F->getCallingConv() != llvm::CallingConv::C)
    return -1;
  unsigned NGRN = 0;
  for (const llvm::Argument &B : F->args()) {
    using llvm::Attribute;
    if (B.hasStructRetAttr()) {
      if (&B == &A)
        return -1;
      continue;
    }
    if (B.hasByValAttr() || B.hasInAllocaAttr() || B.hasPreallocatedAttr() ||
        B.hasNestAttr() || B.hasAttribute(Attribute::SwiftSelf) ||
        B.hasAttribute(Attribute::SwiftError) || B.hasAttribute(Attribute::SwiftAsync))
      return -1;
    llvm::Type *T = B.getType();
    if (T->isFloatingPointTy()) {
      if (&B == &A)
        return -1;
      continue;
    }
    if (!T->isPointerTy() && !(T->isIntegerTy() && T->getIntegerBitWidth() <= 64))
      return -1;
    if (NGRN >= 8)
      return -1;
    if (&B == &A)
      return NGRN;
    ++NGRN;
  }
  return -1;
}

// What the AAPCS64 integer registers x0-x8 hold when a C function is entered.
// Ptr: bit i, xi is a pointer (x8: the sret buffer). Word: bit i, xi is a
// 64-bit integer that may be one, since clang passes a struct of up to 16
// bytes as i64, i128 or [2 x i64] whatever its fields are. Such a word may
// also be a small integer, so it must not go into a pointer map. Returns
// false for a signature that is not modelled.
inline bool a64EntryRegs(const llvm::Function &F, uint64_t &Ptr, uint64_t &Word) {
  using llvm::Attribute;
  Ptr = Word = 0;
  unsigned Used = 0;
  // N registers, or none and then no later argument gets one (AAPCS64 C.13).
  auto Take = [&](unsigned N, uint64_t *Mask) {
    if (Used + N > 8) {
      Used = 8;
      return;
    }
    for (; N; --N, ++Used)
      if (Mask)
        *Mask |= 1ull << Used;
  };
  for (const llvm::Argument &A : F.args()) {
    if (A.hasStructRetAttr() && !A.hasAttribute(Attribute::InReg)) {
      Ptr |= 1ull << 8;
      continue;
    }
    if (A.hasByValAttr() || A.hasInAllocaAttr() || A.hasPreallocatedAttr() ||
        A.hasByRefAttr() || A.hasAttribute(Attribute::InReg) || A.hasNestAttr() ||
        A.hasSwiftSelfAttr() || A.hasSwiftErrorAttr() || A.hasAttribute(Attribute::SwiftAsync))
      return false;
    llvm::Type *T = A.getType();
    auto *Arr = llvm::dyn_cast<llvm::ArrayType>(T);
    llvm::Type *E = Arr ? Arr->getElementType() : T;
    uint64_t N = Arr ? Arr->getNumElements() : 1;
    if (E->isFloatingPointTy() || E->isVectorTy())
      continue; // v0-v7
    if (N > 8)
      return false;
    if (E->isPointerTy()) {
      Take(N, &Ptr);
    } else if (E->isIntegerTy(128)) {
      Used += Used % 2;
      Take(2 * N, &Word);
    } else if (E->isIntegerTy() && E->getIntegerBitWidth() <= 64) {
      Take(N, E->isIntegerTy(64) ? &Word : nullptr);
    } else {
      return false;
    }
  }
  return true;
}

// goc.ptrwords="0,8" on a parameter or a call argument: these words of the
// integer are pointer fields of a struct (goc-color-escape writes it,
// ArgumentWords.cpp).
inline constexpr const char *PtrWordsAttr = "goc.ptrwords";

// Which C integer argument registers hold a pointer on entry: rdi rsi rdx rcx
// r8 r9 on x86-64, x0-x8 on arm64 (a64EntryRegs). Returns false for a
// signature this model does not cover.
inline bool entryPointerRegs(const llvm::Function &F, uint64_t &Mask) {
  using llvm::Attribute;
  Mask = 0;
  if (llvm::Triple(F.getParent()->getTargetTriple()).isAArch64()) {
    uint64_t Words;
    return a64EntryRegs(F, Mask, Words);
  }
  const unsigned NRegs = 6;
  unsigned Used = 0;
  for (const llvm::Argument &A : F.args()) {
    if (A.hasByValAttr())
      continue;
    if (A.hasInAllocaAttr() || A.hasPreallocatedAttr() || A.hasByRefAttr() ||
        A.hasAttribute(Attribute::InReg) || A.hasNestAttr() || A.hasSwiftSelfAttr() ||
        A.hasSwiftErrorAttr() || A.hasAttribute(Attribute::SwiftAsync))
      return false;
    llvm::Type *T = A.getType();
    unsigned Bits = T->isIntegerTy() ? T->getIntegerBitWidth() : 0;
    // Up to 64 bits one register each, also the odd widths (i24, i40...) of
    // small structs.
    if (T->isPointerTy() || (Bits >= 1 && Bits <= 64)) {
      if (Used < NRegs) {
        if (T->isPointerTy() ||
            (Bits == 64 && F.getAttributes().hasParamAttr(A.getArgNo(), PtrWordsAttr)))
          Mask |= 1u << Used;
        ++Used;
      }
    } else if (Bits == 128) {
      if (Used + 2 <= NRegs)
        Used += 2;
    } else if (!T->isFloatingPointTy() && !T->isVectorTy()) { // SSE registers or the stack
      return false;
    }
  }
  return true;
}

// The parameters of F that are structs passed by value in memory, as copies on
// the caller's stack: byval on x86-64. AAPCS64 passes a struct over 16 bytes
// as a plain ptr; the C types are in the goc.abi annotation of F
// (clang/sema/SemaGocColors.cpp; a static function has none, but its calls
// show the copy, see goc-stackmap).
inline llvm::DenseSet<const llvm::Value *> structFormals(const llvm::Function &F) {
  using namespace llvm;
  DenseSet<const Value *> Out;
  for (const Argument &A : F.args())
    if (A.hasByValAttr())
      Out.insert(&A);
  const auto *GA = F.getParent()->getGlobalVariable("llvm.global.annotations");
  const auto *All = GA && GA->hasInitializer() ? dyn_cast<ConstantArray>(GA->getInitializer()) : nullptr;
  if (!All || !Triple(F.getParent()->getTargetTriple()).isAArch64())
    return Out;
  for (const Value *Op : All->operands()) {
    const auto *Entry = dyn_cast<ConstantStruct>(Op);
    if (!Entry || Entry->getNumOperands() < 2 || Entry->getOperand(0)->stripPointerCasts() != &F)
      continue;
    const auto *Str = dyn_cast<GlobalVariable>(Entry->getOperand(1)->stripPointerCasts());
    const auto *Data = Str && Str->hasInitializer() ? dyn_cast<ConstantDataSequential>(Str->getInitializer()) : nullptr;
    if (!Data || !Data->isCString() || !Data->getAsCString().starts_with("goc.abi|"))
      continue;
    SmallVector<StringRef, 8> Types; // goc.abi, the result, the parameters
    Data->getAsCString().split(Types, '|');
    unsigned First = F.hasStructRetAttr() ? 1 : 0;
    if (F.arg_size() - First != Types.size() - 2)
      continue;
    for (unsigned I = 2; I < Types.size(); ++I) {
      const Argument *A = F.getArg(First + I - 2);
      unsigned Size = 0;
      if (Types[I].consume_front("{"))
        Types[I].consumeInteger(10, Size);
      if (A->getType()->isPointerTy() && (Size > 16 || Types[I] == "?"))
        Out.insert(A);
    }
  }
  return Out;
}

inline bool slotIdOf(const llvm::AllocaInst *A, uint64_t &Id) {
  const llvm::MDNode *N = A->getMetadata("goc.slot");
  if (!N || N->getNumOperands() != 1)
    return false;
  auto *C = llvm::mdconst::dyn_extract<llvm::ConstantInt>(N->getOperand(0));
  if (!C)
    return false;
  Id = C->getZExtValue();
  return true;
}

// The id of A, assigning the next free one if it has none.
inline uint64_t slotId(llvm::AllocaInst *A) {
  uint64_t Id;
  if (slotIdOf(A, Id))
    return Id;
  llvm::Function *F = A->getFunction();
  llvm::LLVMContext &C = A->getContext();
  llvm::Type *I64 = llvm::Type::getInt64Ty(C);
  Id = 0;
  if (const llvm::MDNode *N = F->getMetadata("goc.nextslot"))
    if (auto *V = llvm::mdconst::dyn_extract<llvm::ConstantInt>(N->getOperand(0)))
      Id = V->getZExtValue();
  auto Num = [&](uint64_t V) {
    return llvm::MDNode::get(C, {llvm::ConstantAsMetadata::get(llvm::ConstantInt::get(I64, V))});
  };
  A->setMetadata("goc.slot", Num(Id));
  F->setMetadata("goc.nextslot", Num(Id + 1));
  return Id;
}

inline llvm::MDNode *frameWordsTag(llvm::AllocaInst *Slot, llvm::ArrayRef<uint64_t> Offs) {
  llvm::LLVMContext &C = Slot->getContext();
  llvm::Type *I64 = llvm::Type::getInt64Ty(C);
  llvm::SmallVector<llvm::Metadata *, 8> Ops{
      llvm::MDString::get(C, "goc.frame.words"),
      llvm::ConstantAsMetadata::get(llvm::ConstantInt::get(I64, slotId(Slot)))};
  for (uint64_t O : Offs)
    Ops.push_back(llvm::ConstantAsMetadata::get(llvm::ConstantInt::get(I64, O)));
  return llvm::MDNode::get(C, Ops);
}

// Slot ids of F's allocas.
inline llvm::DenseMap<uint64_t, llvm::AllocaInst *> slotMap(const llvm::Function &F) {
  llvm::DenseMap<uint64_t, llvm::AllocaInst *> M;
  for (const llvm::Instruction &I : llvm::instructions(F))
    if (auto *A = llvm::dyn_cast<llvm::AllocaInst>(&I)) {
      uint64_t Id;
      if (slotIdOf(A, Id))
        M[Id] = const_cast<llvm::AllocaInst *>(A);
    }
  return M;
}

// The slot a !goc.frame.words tag refers to, or null.
inline llvm::AllocaInst *frameWordsSlot(const llvm::DenseMap<uint64_t, llvm::AllocaInst *> &M,
                                        const llvm::MDNode *W) {
  if (!W || W->getNumOperands() < 2)
    return nullptr;
  auto *C = llvm::mdconst::dyn_extract<llvm::ConstantInt>(W->getOperand(1));
  return C ? M.lookup(C->getZExtValue()) : nullptr;
}

// Whether V is (inside) a local with words in the frame map (goc-stackmap):
// the pointers read from it may be goroutine stack addresses.
inline bool inFrameWordSlot(const llvm::Value *V) {
  if (!V || !V->getType()->isPointerTy())
    return false;
  auto *A = llvm::dyn_cast<llvm::AllocaInst>(llvm::getUnderlyingObject(V));
  return A && (A->getMetadata("goc.frame.words") || isCopiedRoot(A));
}

} // namespace goc

#endif
