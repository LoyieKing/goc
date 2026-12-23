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

// A pool is a chain of segments (SMDynSeg.cpp). The first is mapped when
// the entry is first taken and kept with it; later ones double in size up to
// MaxSegBytes, and the chain may hold at most the limit set by
// -goc-shadow-stack-max (default 1 GiB, Go's maximum stack size). Segments
// are MAP_NORESERVE: only touched pages count (docs/design/shadow-stack.md §6).
constexpr uint64_t FirstSegBytes = 16ULL << 20;
constexpr uint64_t MaxSegBytes = 256ULL << 20;
// What trimming an emptied pool keeps resident of its first segment.
constexpr uint64_t KeepBytes = 1ULL << 20;
constexpr unsigned TabBits = 14;
constexpr uint64_t TabSize = 1ULL << TabBits;
constexpr uint64_t EntryBytes = 64;
// A chunk of the table: TabSize entries, then the next chunk (0: none).
constexpr uint64_t ChunkNext = TabSize * EntryBytes;
constexpr uint64_t ChunkBytes = ChunkNext + 8;
// Entry fields (all addresses absolute):
//   g      owner; 0: never owned; g|1: given back by g, free for anyone
//   base   pool: the current segment; heap: unused
//   cur    pool: the cursor, inside the current segment
//   top    pool: end of the top header (0: none); heap: the newest block
//   end    pool: end of the current segment
//   spare  pool: a segment kept after it emptied (0: none)
//   total  pool: bytes of the segments in the chain
//   first  pool: the first segment; heap: 1; 0: the entry was never used
constexpr uint64_t EG = 0, EBase = 8, ECur = 16, ETop = 24, EEnd = 32,
                   ESpare = 40, ETotal = 48, EFirst = 56;
// A segment starts with {previous segment (0: none), size, the previous
// segment's cursor when this one was taken}.
constexpr uint64_t SegHeaderBytes = 32;
constexpr uint64_t SPrev = 0, SSize = 8, SCur = 16;
// A pool header and a heap block header are both {prev, depth, entry,
// mark}: mark is the frame's first block on the heap, what its scope slot
// holds while it lives. In the pool the slot holds the header's own address
// and the field is not written. A pool header's prev is the top before it.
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

// The calling goroutine's home slot in the table of K, and whether it owns
// it (its entry may also be elsewhere).
struct HomeEntry {
  Value *G, *Index, *E, *Owner, *Mine;
};
HomeEntry homeEntry(IRBuilder<> &B, Module &M, Kind K);
// Whether the goroutine gave its home slot back and nobody took it since
// (then it owns no entry at all, and this one's shadow stack is empty), and
// taking it again: false if another goroutine was faster.
Value *leftIdle(IRBuilder<> &B, const HomeEntry &H);
Value *retakeEntry(IRBuilder<> &B, const HomeEntry &H);
// The calling goroutine's entry in the table of K (claimed if it has none).
Value *ownEntry(IRBuilder<> &B, Module &M, Kind K);
// Whether the calling goroutine owns entry E.
Value *ownsEntry(IRBuilder<> &B, Value *E);
// The entry named by a header: FATAL with Msg unless the calling goroutine
// owns it. Returns the entry.
Value *headerEntry(IRBuilder<> &B, Function *F, Value *Header, const char *Msg);
// Give the entry back (the goroutine has nothing left on it).
void releaseEntry(IRBuilder<> &B, Value *E);
// The two halves of a header's depth word, both i32: g.stack.hi (Hi) minus
// the scope slot's address, and Hi minus SP (see SMDynTable.cpp).
struct Depths {
  Value *Slot, *Frame;
};
Depths scopeDepths(IRBuilder<> &B, Value *Hi, Value *Scope);
// The depth word.
Value *depthWord(IRBuilder<> &B, Depths D);
// Whether the frame that pushed Header (a pool header or heap block), whose
// scope slot held Mark (i64), is gone, seen from a function's first
// allocation at Depth.
Value *frameDead(IRBuilder<> &B, Value *Depth, Value *Header, Value *Mark);

// Segments (SMDynSeg.cpp). Whether Addr (a header or a cursor) lies in the
// pool's current segment.
Value *inCurrentSegment(IRBuilder<> &B, Value *E, Value *Addr);
// The same for the address of a header, which is never a segment's end.
Value *headerInCurrentSegment(IRBuilder<> &B, Value *E, Value *Header);
// A cold internal function, one copy per module (empty when new).
Function *coldHelper(Module &M, StringRef Name, FunctionType *FT);
// The cursor of a fresh segment with room for Need bytes, now the current
// one (FATAL past the limit).
Value *growPool(IRBuilder<> &B, Value *E, Value *Need);
// Set the cursor to Addr, popping the segments above Addr's and their
// headers first. FATAL if Addr is in no segment of the chain.
void setCursor(IRBuilder<> &B, Value *E, Value *Addr);
// The same if Addr is in the chain (returns true); false and no change if it
// is not (it lay in a segment that has been popped).
Value *unwindTo(IRBuilder<> &B, Value *E, Value *Addr);
// Whether an emptied pool has anything to trim.
Value *poolGrew(IRBuilder<> &B, Value *E);
// Before giving back an emptied entry: back to the first segment, the spare
// unmapped, the first segment's pages past KeepBytes returned to the system.
void trimPool(IRBuilder<> &B, Value *E);
// Map a fresh entry's first segment and point the entry at it.
void mapFirstSegment(IRBuilder<> &B, Value *E);

} // namespace goc::sm::dyn

#endif
