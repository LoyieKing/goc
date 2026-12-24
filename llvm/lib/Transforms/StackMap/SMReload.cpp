//===- SMReload.cpp - stack maps: where a root is saved and read back ------===//
//
// A value with a root slot is in the slot at every safepoint that names it, and
// is read back from there behind one: the copier adjusts the slot, not a
// register. This file chooses where to do both. A constant offset from such a
// value needs no slot of its own: it is added again behind the safepoint.
//===----------------------------------------------------------------------===//

#include "Goc/Internal/StackMap.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/SetVector.h"
#include "llvm/Support/MathExtras.h"

using namespace llvm;

namespace goc::sm {

namespace {
// The part of a block behind Site, its last safepoint before some use, or the
// part before all of them (null). No safepoint separates two uses there.
using Stretch = std::pair<BasicBlock *, Instruction *>;

struct Reloads {
  Function &F;
  Value *V;
  Instruction *Def;
  AllocaInst *Slot;
  ArrayRef<Use *> Uses;
  StringRef Name;
  const LoopInfo &LI;
  const BlockFrequencyInfo &BFI;

  BasicBlock *DefBB;
  // V is Base plus Offset: compute it again instead of reading a slot.
  Value *Base = nullptr;
  int64_t Offset = 0;
  MapVector<BasicBlock *, SmallVector<Instruction *, 4>> Sites;
  // Blocks V is live into, entered behind a safepoint on some path, and with
  // none on some path. A block can be both.
  DenseSet<BasicBlock *> Stale, Clean;
  // Saving: the calls whose map names Slot, and the place next to Def.
  ArrayRef<Instruction *> Mapped;
  Instruction *SaveAt = nullptr;

  Instruction *lastSite(BasicBlock *BB, Instruction *At) {
    Instruction *Last = nullptr;
    if (auto It = Sites.find(BB); It != Sites.end())
      for (Instruction *S : It->second)
        if (S->comesBefore(At))
          Last = S;
    return Last;
  }

  bool analyze() {
    SmallVector<Instruction *, 16> Points;
    for (Use *U : Uses)
      Points.push_back(usePoint(*U));
    CrossCallLiveness L(Def, Points);
    for (Instruction &I : instructions(F)) {
      // Def itself may be a safepoint (a call returning a stack address); the
      // save after it is the definition, not a reload.
      if (&I == Def || !isSafepoint(I) || !L.liveAcross(&I))
        continue;
      if (I.isTerminator())
        report_fatal_error(Twine("goc-stackmap: terminator safepoint in ") + F.getName());
      Sites[I.getParent()].push_back(&I);
    }
    SmallVector<BasicBlock *, 16> Work;
    auto Leave = [&](BasicBlock *BB) {
      for (BasicBlock *S : successors(BB))
        if (L.liveIn.count(S) && !(Def && S == DefBB) && Stale.insert(S).second)
          Work.push_back(S);
    };
    for (auto &E : Sites)
      Leave(E.first);
    while (!Work.empty())
      Leave(Work.pop_back_val());
    auto Pass = [&](BasicBlock *BB) {
      if (!Sites.count(BB))
        for (BasicBlock *S : successors(BB))
          if (L.liveIn.count(S) && !(Def && S == DefBB) && Clean.insert(S).second)
            Work.push_back(S);
    };
    Pass(DefBB);
    while (!Work.empty())
      Pass(Work.pop_back_val());
    return !Sites.empty();
  }

  uint64_t freq(BasicBlock *BB) { return BFI.getBlockFreq(BB).getFrequency(); }

  // The safepoints V has to be saved before if it is not saved at Def: those
  // it reaches in a register. None (false) if that does not do: one of them, or
  // a block that reads the slot, is also reached behind another safepoint.
  bool lateSaves(ArrayRef<BasicBlock *> Readers, SmallSetVector<Instruction *, 8> &Out) {
    for (BasicBlock *BB : Readers)
      if (BB == DefBB || Clean.count(BB))
        return false;
    auto Add = [&](Instruction *S) {
      BasicBlock *BB = S->getParent();
      if (lastSite(BB, S))
        return true; // behind another one, which it was saved before
      bool Fresh = BB == DefBB || Clean.count(BB);
      if (Fresh == Stale.count(BB))
        return false; // both; or neither: named for a use that is not in Uses
      if (Fresh)
        Out.insert(S);
      return true;
    };
    for (auto &E : Sites)
      if (!Add(E.second.front()))
        return false;
    return all_of(Mapped, Add);
  }

  // What saving costs with these blocks reading the slot at their own
  // safepoint-free part, and whether late is the cheaper way.
  std::pair<uint64_t, bool> saveCost(ArrayRef<BasicBlock *> Readers) {
    uint64_t Now = freq(DefBB), Sum = 0;
    SmallSetVector<Instruction *, 8> At;
    if (!lateSaves(Readers, At))
      return {Now, false};
    for (Instruction *S : At)
      Sum = SaturatingAdd(Sum, freq(S->getParent()));
    return Sum < Now ? std::make_pair(Sum, true) : std::make_pair(Now, false);
  }

  void save(ArrayRef<BasicBlock *> Readers) {
    if (Base)
      return;
    SmallSetVector<Instruction *, 8> At;
    if (saveCost(Readers).second)
      lateSaves(Readers, At);
    else
      At.insert(SaveAt);
    for (Instruction *I : At)
      IRBuilder<>(besideMap(I)).CreateStore(V, Slot)->setVolatile(true);
  }

  // A stackmap stays next to its call: goc-reanchor adds roots to it.
  static Instruction *besideMap(Instruction *At) {
    auto *SM = isSafepoint(*At) ? stackmapBefore(At) : nullptr;
    return SM ? SM : At;
  }

  Instruction *load(Instruction *At) {
    IRBuilder<> B(besideMap(At));
    if (Base) {
      auto *G = GetElementPtrInst::Create(B.getInt8Ty(), Base, B.getInt64(Offset));
      if (MDNode *Color = Def->getMetadata("goc.color"))
        G->setMetadata("goc.color", Color);
      return B.Insert(G, V->getName());
    }
    auto *R = B.CreateLoad(V->getType(), Slot, Name);
    R->setVolatile(true);
    return R;
  }

  // Where to read the slot for a use in BB that some safepoint outside BB
  // precedes: in BB, or before the outermost loop around it without one.
  std::pair<Stretch, Instruction *> place(BasicBlock *BB, Instruction *At) {
    for (Loop *Lp = LI.getLoopFor(BB); Lp; Lp = Lp->getParentLoop()) {
      BasicBlock *Pre = Lp->getLoopPreheader();
      if (!Pre || Lp->contains(DefBB) ||
          any_of(Sites, [&](auto &E) { return Lp->contains(E.first); }))
        break;
      BB = Pre;
      At = Pre->getTerminator();
    }
    return {{BB, lastSite(BB, At)}, At};
  }

  unsigned run() {
    if (!analyze()) {
      save({});
      return 0;
    }
    // Each use that must not read V, with the stretch it reads the slot in.
    struct Read {
      Use *U;
      Stretch In;
    };
    SmallVector<Read, 16> Reads;
    MapVector<Stretch, Instruction *> First; // the earliest use in it
    SmallVector<BasicBlock *, 16> Joins;     // blocks whose uses need a PHI else
    for (Use *U : Uses) {
      Instruction *At = usePoint(*U);
      BasicBlock *BB = At->getParent();
      Stretch In{BB, lastSite(BB, At)};
      if (!In.second) {
        if (!Stale.count(BB))
          continue;
        Joins.push_back(BB);
        if (!Base) // the sum costs nothing as an operand's address
          std::tie(In, At) = place(BB, At);
      }
      Reads.push_back({U, In});
      Instruction *&F = First[In];
      if (!F || At->comesBefore(F))
        F = At;
    }
    SmallVector<BasicBlock *, 16> Readers;
    for (auto &E : First)
      if (!E.first.second)
        Readers.push_back(E.first.first);
    if (!Base && !Joins.empty() && !readAtUses(First, Joins, Readers)) {
      save({});
      return joinAfterSafepoints();
    }
    save(Readers);
    DenseMap<Stretch, Instruction *> Loads;
    for (auto &E : First)
      Loads[E.first] = load(E.second);
    for (Read &R : Reads)
      R.U->set(Loads[R.In]);
    return Loads.size();
  }

  // Reading the slot where the value is used costs a load each time the use
  // is reached. The other way is to read it right after the safepoints and
  // join those values with PHIs. That is less work if the safepoints are on
  // cold paths of a hot loop, and holds a register (or a second stack slot)
  // on the way. Compare how often each of them loads and saves.
  bool readAtUses(const MapVector<Stretch, Instruction *> &First, ArrayRef<BasicBlock *> Joins,
                  ArrayRef<BasicBlock *> Readers) {
    auto Sum = [&](uint64_t &Total, BasicBlock *BB) { Total = SaturatingAdd(Total, freq(BB)); };
    uint64_t Late = saveCost(Readers).first, Early = saveCost({}).first;
    SmallSetVector<Instruction *, 16> After; // the safepoints with a reload
    for (auto &E : First) {
      Sum(Late, E.first.first);
      if (E.first.second)
        After.insert(E.first.second);
    }
    SmallSetVector<BasicBlock *, 16> Need(Joins.begin(), Joins.end());
    for (unsigned N = 0; N < Need.size(); ++N)
      for (BasicBlock *P : predecessors(Need[N])) {
        if (auto It = Sites.find(P); It != Sites.end())
          After.insert(It->second.back());
        else if (P != DefBB)
          Need.insert(P);
      }
    for (Instruction *S : After)
      Sum(Early, S->getParent());
    return Late <= Early;
  }

  unsigned joinAfterSafepoints() {
    SmallVector<Instruction *, 16> All;
    // The value behind each safepoint; V behind Def, or null on entry.
    DenseMap<Instruction *, Value *> Behind;
    SSAUpdater SSA;
    SSA.Initialize(V->getType(), Name);
    SSA.AddAvailableValue(DefBB, V);
    for (auto &E : Sites) {
      for (Instruction *S : E.second)
        Behind[S] = All.emplace_back(load(S->getNextNode()));
      SSA.AddAvailableValue(E.first, All.back());
    }
    for (Use *U : Uses) {
      Instruction *At = usePoint(*U);
      BasicBlock *BB = At->getParent();
      if (Instruction *S = lastSite(BB, At))
        U->set(Behind[S]);
      else if (BB != DefBB && Stale.count(BB))
        U->set(isa<PHINode>(U->getUser()) ? SSA.GetValueAtEndOfBlock(BB)
                                         : SSA.GetValueInMiddleOfBlock(BB));
    }
    // Of a run of safepoints without a use between them only the last one's
    // load is read. The backend may not drop a volatile load; do it here.
    unsigned Kept = 0;
    for (Instruction *R : All) {
      if (R->use_empty())
        R->eraseFromParent();
      else
        ++Kept;
    }
    return Kept;
  }
};
} // namespace

// Rewrite Uses of V so that a use reads V itself where no safepoint lies on a
// path from its definition (Def, or the entry when Def is null), and a
// volatile load of Slot otherwise. The copier adjusts Slot only inside a
// safepoint, so up to the next one the loaded value and the slot agree. V is
// stored in Slot at SaveAt, next to its definition, or before the first
// safepoints on its way if they are reached less often, but always before the
// calls Mapped, whose stack maps name Slot.
unsigned rewriteWithSafepointReloads(Function &F, Value *V, Instruction *Def, AllocaInst *Slot,
                                     Instruction *SaveAt, ArrayRef<Use *> Uses,
                                     ArrayRef<Instruction *> Mapped, StringRef Name,
                                     const LoopInfo &LI, const BlockFrequencyInfo &BFI) {
  BasicBlock *DefBB = Def ? Def->getParent() : &F.getEntryBlock();
  Reloads R{F, V, Def, Slot, Uses, Name, LI, BFI, DefBB};
  R.Mapped = Mapped;
  R.SaveAt = SaveAt;
  return R.run();
}

// A field's address is its object's plus a constant, and O3 computes one that
// is used often once, at the top. Each would be a root of its own: a slot, a
// store, and a load behind every call. Add the constant again behind the
// safepoints; then only the object's address is live across them. Roots are
// the values that get a slot; the base must be one, or an argument, which
// goc-reanchor gives a slot. Returns whether anything changed, and drops from
// Roots what has no use left.
bool sinkConstantOffsets(Function &F, SmallVectorImpl<Instruction *> &Roots, const LoopInfo &LI,
                         const BlockFrequencyInfo &BFI) {
  const DataLayout &DL = F.getParent()->getDataLayout();
  DenseSet<Value *> Rooted(Roots.begin(), Roots.end());
  unsigned N = 0;
  for (Instruction *V : Roots) {
    if (!isa<GetElementPtrInst>(V) || rematerializableFrameAddress(V, DL))
      continue;
    int64_t Off = 0;
    Value *Base = V;
    while (auto *G = dyn_cast<GetElementPtrInst>(Base)) {
      APInt Step(DL.getIndexTypeSizeInBits(G->getType()), 0);
      if (!G->accumulateConstantOffset(DL, Step))
        break;
      Off += Step.getSExtValue();
      Base = G->getPointerOperand();
    }
    auto *A = dyn_cast<Argument>(Base);
    if (Base == V || !(A ? !A->hasByValAttr() : Rooted.count(Base) != 0))
      continue;
    SmallVector<Use *, 16> Uses;
    for (Use &U : V->uses())
      Uses.push_back(&U);
    Reloads R{F, V, V, nullptr, Uses, "", LI, BFI, V->getParent(), Base, Off};
    N += R.run();
  }
  // In reverse, so that the inner one of two offsets goes as well.
  for (Instruction *&V : reverse(Roots))
    if (isa<GetElementPtrInst>(V) && V->use_empty()) {
      V->eraseFromParent();
      V = nullptr;
    }
  erase(Roots, nullptr);
  return N != 0;
}

} // namespace goc::sm
