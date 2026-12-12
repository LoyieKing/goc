//===- SMDynTable.h - per-goroutine tables of the dynamic-alloca API --===//
//
// Shared by SMDynAlloc.cpp (--fast-stack-alloca pools) and SMDynHeap.cpp
// (--no-fast-stack-alloca malloc chains). See SMDynTable.cpp.

#ifndef GOC_SM_DYNTABLE_H
#define GOC_SM_DYNTABLE_H

#include "Goc/Internal/StackMap.h"

namespace goc::sm::dyn {

using namespace llvm;

// Which table: the pools' (goc.alloca.tab) or the malloc chains'
// (goc.alloca.htab). Both have the same layout.
enum class Kind { Pool, Heap };

// 256 MiB of address space per pool (MAP_NORESERVE: only touched pages
// count). It holds VLAs and, under --shadow-stack, the shadow frames, which
// together outgrow the 16 MiB goroutine stack QuickJS checks against
// (docs/design/shadow-stack.md §6).
constexpr uint64_t PoolBytes = 256ULL << 20;
constexpr unsigned TabBits = 14;
constexpr uint64_t TabSize = 1ULL << TabBits;
constexpr uint64_t EntryBytes = 32;
// A chunk of the table: TabSize entries, then the next chunk (0: none).
constexpr uint64_t ChunkNext = TabSize * EntryBytes;
constexpr uint64_t ChunkBytes = ChunkNext + 8;
// Entry fields: owner g (0: free), base (pool address; 1 for a heap entry;
// 0: never used), cursor, top (pool: end of the top header; heap: the
// newest block).
constexpr uint64_t EG = 0, EBase = 8, EOff = 16, ETop = 24;
// A pool header and a heap block header are both {prev, depth, entry,
// mark}: mark is the frame's mark (the header itself in the pool; the
// frame's first block on the heap), what its scope slot holds while it lives.
constexpr uint64_t HeaderBytes = 32;
constexpr uint64_t HPrev = 0, HDepth = 8, HEntry = 16, HMark = 24;

inline Value *field(IRBuilder<> &B, Value *P, uint64_t Off) {
  return B.CreateConstInBoundsGEP1_64(B.getInt8Ty(), P, Off);
}
inline Value *loadField(IRBuilder<> &B, Value *P, uint64_t Off) {
  return B.CreateLoad(B.getInt64Ty(), field(B, P, Off));
}
inline void storeField(IRBuilder<> &B, Value *P, uint64_t Off, Value *V) {
  B.CreateStore(V, field(B, P, Off));
}

// The calling goroutine's entry in the table of K (claimed if it has none).
Value *ownEntry(IRBuilder<> &B, Module &M, Kind K);
// The entry named by a header: FATAL with Msg unless the calling goroutine
// owns it. Returns the entry.
Value *headerEntry(IRBuilder<> &B, Function *F, Value *Header, const char *Msg);
// Give the entry back (the goroutine has nothing left on it).
void releaseEntry(IRBuilder<> &B, Value *E);
// depth of a scope slot: g.stack.hi minus its address (see SMDynTable.cpp).
Value *scopeDepth(IRBuilder<> &B, Value *Scope);
// Whether the frame that pushed Header (a pool header or heap block) is
// gone, seen from a function's first allocation at Depth through Scope.
Value *frameDead(IRBuilder<> &B, Value *Scope, Value *Depth, Value *Header);

} // namespace goc::sm::dyn

#endif
