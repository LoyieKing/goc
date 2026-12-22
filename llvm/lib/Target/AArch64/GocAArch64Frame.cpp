//===- GocAArch64Frame.cpp - LR at 0(RSP) for Go's arm64 unwinder --------===//
//
// See Goc/AArch64Frame.h.
//
//===----------------------------------------------------------------------===//
#include "Goc/AArch64Frame.h"
#include "Goc/SlotMD.h"

#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/PostOrderIterator.h"
#include "llvm/CodeGen/LivePhysRegs.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/CodeGen/TargetFrameLowering.h"
#include "llvm/CodeGen/TargetInstrInfo.h"
#include "llvm/CodeGen/TargetRegisterInfo.h"
#include "llvm/CodeGen/TargetSubtargetInfo.h"
#include "llvm/IR/Function.h"
#include "llvm/CodeGen/PseudoSourceValue.h"
#include <climits>
#include <map>
#include <set>
#include "llvm/Support/ErrorHandling.h"

using namespace llvm;

namespace {

constexpr unsigned LRArea = 16; // LR word + pad, keeps SP 16-aligned

unsigned findOpcode(const TargetInstrInfo &TII, StringRef N) {
  static StringMap<unsigned> Cache;
  auto It = Cache.find(N);
  if (It != Cache.end())
    return It->second;
  for (unsigned I = 0, E = TII.getNumOpcodes(); I < E; ++I)
    if (TII.getName(I) == N)
      return Cache[N] = I;
  report_fatal_error("goc: AArch64 opcode " + Twine(N) + " not found");
}

Register findReg(const TargetRegisterInfo &TRI, StringRef N) {
  for (unsigned I = 1, E = TRI.getNumRegs(); I < E; ++I)
    if (StringRef(TRI.getName(I)) == N)
      return I;
  report_fatal_error("goc: AArch64 register " + Twine(N) + " not found");
}

struct GocA64CallFrame : MachineFunctionPass {
  static char ID;
  GocA64CallFrame() : MachineFunctionPass(ID) {}
  StringRef getPassName() const override { return "goc arm64 LR area in call frames"; }

  // Byte scale of an unsigned-offset load/store's immediate, 0 if MI is not
  // one we rewrite. Unscaled (STUR/LDUR) forms return 1 with Unscaled set.
  static unsigned immScale(StringRef N, bool &Unscaled, bool &Pair) {
    Unscaled = N.starts_with("STUR") || N.starts_with("LDUR");
    Pair = N.starts_with("STP") || N.starts_with("LDP");
    if (Unscaled)
      return 1;
    if (!N.ends_with("ui") && !(Pair && N.ends_with("i")))
      return 0;
    N = N.drop_front(3); // STR / LDR / STP / LDP: the rest names the width
    if (N.contains("Q"))
      return 16;
    if (N.contains("X") || N.contains("D"))
      return 8;
    if (N.contains("W") || N.contains("S"))
      return 4;
    if (N.contains("HH") || N.contains("H"))
      return 2;
    if (N.contains("BB") || N.contains("B"))
      return 1;
    return 0;
  }

  // Shift an SP-relative address by LRArea. Pre-PEI the call lowering
  // writes stack arguments through "COPY $sp" vregs (or $sp itself).
  void shift(MachineInstr &MI, unsigned BaseIdx, const TargetInstrInfo &TII, StringRef Fn) {
    StringRef N = TII.getName(MI.getOpcode());
    if (N == "ADDXri" && BaseIdx == 1) {
      if (MI.getOperand(3).getImm() != 0)
        report_fatal_error("goc: " + Fn + ": shifted add from SP in a call sequence");
      MI.getOperand(2).setImm(MI.getOperand(2).getImm() + LRArea);
      return;
    }
    bool Unscaled, Pair;
    unsigned Scale = immScale(N, Unscaled, Pair);
    unsigned ImmIdx = BaseIdx + 1;
    if (!Scale || ImmIdx >= MI.getNumOperands() || !MI.getOperand(ImmIdx).isImm())
      report_fatal_error("goc: " + Fn + ": unexpected use of SP in a call sequence: " + N);
    int64_t Imm = MI.getOperand(ImmIdx).getImm() + LRArea / Scale;
    if (Unscaled && (Imm < -256 || Imm > 255))
      report_fatal_error("goc: " + Fn + ": stack argument offset out of range");
    MI.getOperand(ImmIdx).setImm(Imm);
  }

  bool runOnMachineFunction(MachineFunction &MF) override {
    const TargetInstrInfo &TII = *MF.getSubtarget().getInstrInfo();
    const TargetRegisterInfo &TRI = *MF.getSubtarget().getRegisterInfo();
    MachineRegisterInfo &MRI = MF.getRegInfo();
    MachineFrameInfo &MFI = MF.getFrameInfo();
    Register SP = findReg(TRI, "SP");
    unsigned Setup = TII.getCallFrameSetupOpcode();
    unsigned Destroy = TII.getCallFrameDestroyOpcode();
    bool Changed = false;
    // Incoming stack arguments (fixed objects at or above the entry SP)
    // sit LRArea higher: every caller keeps its LR copy below them.
    for (int FI = MFI.getObjectIndexBegin(); FI < 0; ++FI)
      if (MFI.getObjectOffset(FI) >= 0) {
        MFI.setObjectOffset(FI, MFI.getObjectOffset(FI) + LRArea);
        Changed = true;
      }
    for (MachineBasicBlock &MBB : MF) {
      bool InSeq = false;
      SmallVector<MachineInstr *, 8> Uses;
      for (MachineInstr &MI : MBB) {
        unsigned Opc = MI.getOpcode();
        if (Opc == Setup || Opc == Destroy) {
          MI.getOperand(0).setImm(MI.getOperand(0).getImm() + LRArea);
          InSeq = Opc == Setup;
          Changed = true;
          continue;
        }
        if (!InSeq || MI.isCall())
          continue;
        // Stores of outgoing arguments: base $sp, or a vreg copied from it.
        for (unsigned I = 0; I < MI.getNumOperands(); ++I) {
          const MachineOperand &O = MI.getOperand(I);
          if (!O.isReg() || !O.isUse() || !O.getReg() || O.isImplicit())
            continue;
          bool FromSP = O.getReg() == SP;
          if (!FromSP && O.getReg().isVirtual())
            if (MachineInstr *D = MRI.getUniqueVRegDef(O.getReg()))
              FromSP = D->isCopy() && D->getOperand(1).getReg() == SP;
          if (FromSP && !MI.isCopy()) {
            shift(MI, I, TII, MF.getName());
            break;
          }
        }
      }
    }
    // A leaf has a frame too (-frame-pointer=all), and a hardware fault
    // in it is unwound like any frame: Go's sigpanic reads the faulting
    // frame's return address at 0(RSP), where LLVM would put x29. Reserve
    // the same area with an empty call-frame pair; PEI then keeps
    // [sp, sp+16) below the locals and GocA64SaveLR copies LR there.
    bool AnyCallFrame = false;
    for (MachineBasicBlock &MBB : MF)
      for (MachineInstr &MI : MBB)
        AnyCallFrame |= MI.getOpcode() == Setup || MI.getOpcode() == Destroy;
    if (!AnyCallFrame && !MF.empty()) {
      MachineBasicBlock &Entry = MF.front();
      MachineBasicBlock::iterator At = Entry.getFirstNonPHI();
      DebugLoc DL;
      BuildMI(Entry, At, DL, TII.get(Setup)).addImm(LRArea).addImm(0);
      BuildMI(Entry, At, DL, TII.get(Destroy)).addImm(LRArea).addImm(0);
      // ISel derived AdjustsStack from the call frames it built; PEI adds
      // the reserved call-frame area to the frame only when it is set.
      MFI.setAdjustsStack(true);
      Changed = true;
    }
    if (Changed && MFI.hasVarSizedObjects())
      report_fatal_error("goc: " + MF.getName() +
                         ": arm64 functions with variable-sized allocas are not supported");
    return Changed;
  }
};
char GocA64CallFrame::ID = 0;

// Between register allocation and PEI: x30 and x29 are saved first, so they are
// at the top of the frame, as in Darwin's ABI. The Linux order puts x19 there,
// at entry SP - 8, and Go 1.21 and later correct that word in every frame when
// a stack moves (it is where Go saves x29). The caller corrects x19 too, after
// its call: twice is wrong (see GocA64FrameAddrFix). With an odd number of
// saved registers the word could also be a hole that PEI gives to a local. A
// return address there is never touched.
struct GocA64SaveOrder : MachineFunctionPass {
  static char ID;
  GocA64SaveOrder() : MachineFunctionPass(ID) {}
  StringRef getPassName() const override { return "goc arm64 callee-saved register order"; }

  bool runOnMachineFunction(MachineFunction &MF) override {
    const TargetRegisterInfo &TRI = *MF.getSubtarget().getRegisterInfo();
    MachineRegisterInfo &MRI = MF.getRegInfo();
    MCPhysReg FP = findReg(TRI, "FP"), LR = findReg(TRI, "LR");
    SmallVector<MCPhysReg, 32> Order{LR, FP};
    for (const MCPhysReg *R = MRI.getCalleeSavedRegs(); *R; ++R)
      if (*R != LR && *R != FP)
        Order.push_back(*R);
    MRI.setCalleeSavedRegs(Order);
    return true;
  }
};
char GocA64SaveOrder::ID = 0;

struct GocA64SaveLR : MachineFunctionPass {
  static char ID;
  GocA64SaveLR() : MachineFunctionPass(ID) {}
  StringRef getPassName() const override { return "goc arm64 LR copy at 0(RSP)"; }
  bool runOnMachineFunction(MachineFunction &MF) override {
    const MachineFrameInfo &MFI = MF.getFrameInfo();
    if (MFI.getStackSize() < LRArea)
      return false;
    // Without AdjustsStack PEI leaves the area out of the frame, and [sp]
    // is the saved x29.
    if (MFI.getMaxCallFrameSize() < LRArea || !MFI.adjustsStack())
      report_fatal_error("goc: " + MF.getName() + ": arm64 frame has no LR area");
    const TargetInstrInfo &TII = *MF.getSubtarget().getInstrInfo();
    const TargetRegisterInfo &TRI = *MF.getSubtarget().getRegisterInfo();
    MachineBasicBlock &Entry = MF.front();
    // After the last frame-setup instruction (SP is final, LR untouched).
    MachineBasicBlock::iterator At = Entry.begin();
    for (auto I = Entry.begin(), E = Entry.end(); I != E; ++I)
      if (I->getFlag(MachineInstr::FrameSetup))
        At = std::next(I);
    BuildMI(Entry, At, DebugLoc(), TII.get(findOpcode(TII, "STRXui")))
        .addReg(findReg(TRI, "LR"))
        .addReg(findReg(TRI, "SP"))
        .addImm(0)
        .setMIFlag(MachineInstr::FrameSetup);
    return true;
  }
};
char GocA64SaveLR::ID = 0;

// Frame addresses that survive a call. The call can copy the goroutine
// stack: SP and X29 come back adjusted (sched.sp, the marked X29 slots),
// but a callee-saved register or a register-allocator spill slot still
// holds the old address. Before such a call the old SP goes to 8(RSP) (the
// pad word of the LR area); after it, every live CSR and spill slot that
// may hold a frame-derived value gets the same correction copystack's
// adjustpointer applies: old.lo <= v < old.hi ? v + delta : v, with
// delta = SP - oldSP and old.hi = g.stack.hi - delta. When the stack did
// not move, delta is 0 and nothing changes.
//
// The range test is only right for a word that still holds the old value. The
// two stacks may overlap in part (stacks of 32 KiB and up are cut from the
// page heap), and then an address that is already corrected can lie in the old
// range too. So nothing that Go corrects may be corrected here again:
//   - the x29 saved in the frame record: GocObjTables marks it;
//   - the word at entry SP - 8, which Go 1.21 and later correct in every frame:
//     GocA64SaveOrder has x30 saved there, a code address.
struct GocA64FrameAddrFix : MachineFunctionPass {
  static char ID;
  GocA64FrameAddrFix() : MachineFunctionPass(ID) {}
  StringRef getPassName() const override { return "goc arm64 frame-address repair after calls"; }

  struct State {
    uint32_t Regs = 0;      // bit i: Xi may hold a frame-derived value
    std::set<int> Slots;    // spill slots that may hold one
    // Xi -> (frame index of a stack-map root slot (goc.arganchor,
    // goc.anchor, goc.spill.root), byte offset): Xi = *slot + offset on
    // every path.
    std::map<unsigned, std::pair<int, int64_t>> Root;
    bool Init = false; // Root holds a joined value (intersection identity)
    bool operator==(const State &O) const {
      return Regs == O.Regs && Slots == O.Slots && Root == O.Root;
    }
    bool operator!=(const State &O) const { return !(*this == O); }
    void join(const State &O) {
      Regs |= O.Regs;
      Slots.insert(O.Slots.begin(), O.Slots.end());
      if (!Init) {
        Root = O.Root;
        Init = true;
        return;
      }
      for (auto It = Root.begin(); It != Root.end();) {
        auto J = O.Root.find(It->first);
        if (J == O.Root.end() || J->second != It->second)
          It = Root.erase(It);
        else
          ++It;
      }
    }
  };

  const TargetRegisterInfo *TRI = nullptr;
  const TargetInstrInfo *TII = nullptr;
  const MachineFrameInfo *MFI = nullptr;
  DenseMap<const Value *, int> RootFI; // copied-root alloca -> frame index
  DenseSet<int> CSRSlots;              // save slots of callee-saved registers

  // The root slot a full-width load reads, or INT_MIN. Volatile reloads of
  // a root keep the IR alloca on the memoperand; spill-style accesses name
  // the fixed stack object.
  int rootSlot(const MachineInstr &MI) const {
    for (const MachineMemOperand *MMO : MI.memoperands()) {
      if (!MMO->getSize().hasValue() || MMO->getSize().getValue() != 8)
        continue;
      if (const Value *V = MMO->getValue()) {
        auto It = RootFI.find(V);
        if (It != RootFI.end())
          return It->second;
      }
      if (auto *PSV = dyn_cast_or_null<FixedStackPseudoSourceValue>(MMO->getPseudoValue()))
        for (auto &P : RootFI)
          if (P.second == PSV->getFrameIndex())
            return P.second;
    }
    return INT_MIN;
  }

  bool is64(Register R) const {
    return TRI->getRegSizeInBits(*TRI->getMinimalPhysRegClass(R)) == 64;
  }

  // Byte step of a pre/post-indexed load or store's base writeback (LDR/STR
  // imm9 is in bytes, LDP/STP imm7 in units of one register), or false.
  bool writebackStep(const MachineInstr &MI, int64_t &Step) const {
    StringRef N = TII->getName(MI.getOpcode());
    if (!N.ends_with("pre") && !N.ends_with("post"))
      return false;
    if (!(N.starts_with("LD") || N.starts_with("ST")))
      return false;
    const MachineOperand &Imm = MI.getOperand(MI.getNumOperands() - 1);
    if (!Imm.isImm())
      return false;
    int64_t Scale = 1;
    if (N.starts_with("LDP") || N.starts_with("STP")) {
      Scale = N.contains("Q") ? 16 : (N.contains("X") || N.contains("D")) ? 8 : 4;
    }
    Step = Imm.getImm() * Scale;
    return true;
  }

  // Root tracking (the x86 fix's rule 7): Go rewrites a root slot when it
  // copies the stack, but a callee-saved register holding a value computed
  // from the slot (a copy, or the copy plus a constant: &a->tab[1]) comes
  // back from the call with the old bits. After the call such a register is
  // recomputed from the slot.
  void stepRoot(const MachineInstr &MI, State &S) const {
    if (MI.isCall()) {
      for (auto It = S.Root.begin(); It != S.Root.end();)
        It = It->first >= 19 && It->first <= 27 ? std::next(It) : S.Root.erase(It);
      return;
    }
    int FI = rootSlot(MI);
    if (MI.mayStore()) {
      // A store that may write a root slot (any width, or one we cannot
      // place) ends every copy of it; a plain 8-byte store of a register
      // makes that register the copy.
      std::set<int> Hit;
      bool Unknown = MI.memoperands_empty();
      for (const MachineMemOperand *MMO : MI.memoperands()) {
        const Value *V = MMO->getValue();
        auto *PSV = dyn_cast_or_null<FixedStackPseudoSourceValue>(MMO->getPseudoValue());
        if (V) {
          auto It = RootFI.find(V);
          // Another address cannot be a root slot: their address does not
          // escape (goc::isCopiedRoot).
          if (It != RootFI.end())
            Hit.insert(It->second);
        } else if (PSV) {
          for (auto &P : RootFI)
            if (P.second == PSV->getFrameIndex())
              Hit.insert(P.second);
        } else if (!MMO->getPseudoValue()) {
          Unknown = true;
        }
      }
      for (auto It = S.Root.begin(); It != S.Root.end();)
        It = Unknown || Hit.count(It->second.first) ? S.Root.erase(It) : std::next(It);
      if (FI != INT_MIN && Hit.size() == 1 && !Unknown && MI.getNumExplicitDefs() == 0) {
        const MachineOperand &V = MI.getOperand(0);
        int I = V.isReg() ? xIndex(V.getReg()) : -1;
        if (I >= 0 && I < 29 && is64(V.getReg()))
          S.Root[I] = {FI, 0};
      }
      // Fall through: a writeback store still redefines its base.
      if (!MI.mayLoad() && MI.getNumExplicitDefs() == 0)
        return;
    }
    bool Known = false;
    std::pair<int, int64_t> From;
    auto tracked = [&](const MachineOperand &O, std::pair<int, int64_t> &R) {
      if (!O.isReg())
        return false;
      auto It = S.Root.find(xIndex(O.getReg()));
      if (xIndex(O.getReg()) < 0 || It == S.Root.end())
        return false;
      R = It->second;
      return true;
    };
    unsigned Opc = MI.getOpcode();
    int64_t Step;
    Register WB;
    if (MI.mayLoad() && !MI.mayStore() && FI != INT_MIN) {
      From = {FI, 0};
      Known = true;
    } else if (Opc == op("ORRXrs") && MI.getOperand(1).getReg() == XZR && MI.getOperand(3).getImm() == 0) {
      Known = tracked(MI.getOperand(2), From);
    } else if ((Opc == op("ADDXri") || Opc == op("SUBXri")) && MI.getOperand(2).isImm()) {
      if ((Known = tracked(MI.getOperand(1), From))) {
        int64_t Imm = MI.getOperand(2).getImm() << MI.getOperand(3).getImm();
        From.second += Opc == op("ADDXri") ? Imm : -Imm;
      }
    } else if (writebackStep(MI, Step)) {
      // Operand 0 is the written-back base; its input is the tied use.
      WB = MI.getOperand(0).getReg();
      for (const MachineOperand &U : MI.uses())
        if (U.isReg() && U.isTied() && U.getReg() == WB && tracked(U, From)) {
          From.second += Step;
          Known = true;
        }
    }
    // all_defs: an INLINEASM output is a def operand past getNumExplicitDefs()
    // (goc's `mov $0, x28` g read), which MI.defs() does not visit.
    for (const MachineOperand &D : MI.all_defs()) {
      if (!D.getReg())
        continue;
      int I = xIndex(D.getReg());
      if (I < 0 || I >= 29)
        continue;
      bool This = WB ? D.getReg() == WB : true;
      if (Known && This && is64(D.getReg()))
        S.Root[I] = From;
      else
        S.Root.erase(I);
    }
  }
  Register X[31];
  Register SP, FP, XZR, G;

  int xIndex(Register R) const {
    for (unsigned I = 0; I < 31; ++I)
      if (X[I] == R || (TRI->isSubRegister(X[I], R)))
        return I;
    return -1;
  }
  unsigned op(StringRef N) const { return findOpcode(*TII, N); }

  bool tainted(const State &S, Register R) const {
    if (R == SP || R == FP)
      return true;
    int I = xIndex(R);
    return I >= 0 && I != 29 && I != 30 && (S.Regs >> I & 1);
  }

  // Load or store R at SP + Off; Tmp holds the address when Off does not fit.
  MachineInstr *slotAccess(MachineBasicBlock &MBB, MachineBasicBlock::iterator At,
                           const DebugLoc &DL, StringRef Op, Register R, int64_t Off,
                           Register Tmp) const {
    if (Off < 0 || Off % 8 || Off >= 1 << 24)
      report_fatal_error("goc: " + MBB.getParent()->getName() +
                         ": slot out of range for the frame-address repair");
    Register Base = SP;
    if (Off / 8 > 4095) {
      BuildMI(MBB, At, DL, TII->get(op("ADDXri")), Tmp).addReg(SP).addImm(Off >> 12).addImm(12);
      Base = Tmp;
      Off &= 0xFFF;
    }
    return BuildMI(MBB, At, DL, TII->get(op(Op)))
        .addReg(R, getDefRegState(Op.starts_with("LDR")))
        .addReg(Base)
        .addImm(Off / 8);
  }

  // The spill slots MI reads or writes (an LDP/STP the load/store optimizer
  // merged names two), each with its access size (0: unknown). The save
  // slots are left out: those of x19-x28 hold the caller's values, which the
  // caller corrects after its own call, Go corrects the saved x29, and the
  // saved x30 is a code address.
  SmallVector<std::pair<int, uint64_t>, 2> spillRefs(const MachineInstr &MI) const {
    SmallVector<std::pair<int, uint64_t>, 2> R;
    for (const MachineMemOperand *MMO : MI.memoperands())
      if (auto *PSV = dyn_cast_or_null<FixedStackPseudoSourceValue>(MMO->getPseudoValue())) {
        int FI = PSV->getFrameIndex();
        if (MFI->isSpillSlotObjectIndex(FI) && !CSRSlots.count(FI))
          R.push_back({FI, MMO->getSize().hasValue() ? MMO->getSize().getValue() : 0});
      }
    return R;
  }

  void step(const MachineInstr &MI, State &S) const {
    stepRoot(MI, S);
    if (MI.isCall()) {
      // Caller-saved registers die; x19-x28 survive (repaired after).
      S.Regs &= 0x1FF80000u;
      return;
    }
    bool Val = false; // the value written by MI may be frame-derived
    auto Spills = spillRefs(MI);
    if (MI.mayStore() && !Spills.empty()) {
      // str/stp Xt(, Xt2), [slot]: the stored registers are the explicit
      // uses before the base (the last one). A merged STP may pair a frame
      // address with a plain value; both slots count (repairing a value
      // outside the old stack is a no-op). Any other width ends the slot's
      // frame address: an 8-byte repair would read the new low bytes with
      // the old high ones.
      SmallVector<Register, 3> Uses;
      for (const MachineOperand &U : MI.uses())
        if (U.isReg() && U.getReg() && !U.isImplicit())
          Uses.push_back(U.getReg());
      bool T = false;
      for (unsigned I = 0; I + 1 < Uses.size(); ++I)
        T |= tainted(S, Uses[I]);
      for (auto &[FI, Size] : Spills)
        if (T && Size == 8)
          S.Slots.insert(FI);
        else
          S.Slots.erase(FI);
      return;
    }
    if (MI.mayLoad()) {
      for (auto &[FI, Size] : Spills)
        Val |= Size == 8 && S.Slots.count(FI);
      // A pointer read from a local that the frame map covers: Go moves the
      // local, not this copy, which may be spilled across a call.
      for (const MachineMemOperand *MMO : MI.memoperands())
        Val |= goc::inFrameWordSlot(MMO->getValue());
    } else if (!MI.mayStore()) {
      unsigned Opc = MI.getOpcode();
      bool Sub = Opc == op("SUBXrr") || Opc == op("SUBXrs") || Opc == op("SUBSXrr") ||
                 Opc == op("SUBSXrs");
      unsigned NTaint = 0, NUse = 0;
      for (const MachineOperand &U : MI.uses())
        if (U.isReg() && U.getReg() && !U.isImplicit()) {
          ++NUse;
          NTaint += tainted(S, U.getReg());
        }
      // A difference of two frame addresses is a plain integer.
      Val = NTaint > 0 && !(Sub && NTaint == 2);
    }
    // all_defs: an INLINEASM output is a def operand past getNumExplicitDefs()
    // (goc's `mov $0, x28` g read), which MI.defs() does not visit.
    for (const MachineOperand &D : MI.all_defs()) {
      if (!D.getReg())
        continue;
      int I = xIndex(D.getReg());
      if (I < 0 || I >= 29)
        continue;
      // ldp x1, x2, [x8, #-24]!: the base written back is no loaded value.
      bool FromBase = (MI.mayLoad() || MI.mayStore()) && D.isTied() &&
                      tainted(S, MI.getOperand(MI.findTiedOperandIdx(MI.getOperandNo(&D)))
                                     .getReg());
      if ((Val || FromBase) && TRI->getRegSizeInBits(*TRI->getMinimalPhysRegClass(D.getReg())) == 64)
        S.Regs |= 1u << I;
      else
        S.Regs &= ~(1u << I);
    }
  }

  bool runOnMachineFunction(MachineFunction &MF) override {
    TII = MF.getSubtarget().getInstrInfo();
    TRI = MF.getSubtarget().getRegisterInfo();
    MFI = &MF.getFrameInfo();
    for (unsigned I = 0; I < 29; ++I)
      X[I] = findReg(*TRI, "X" + std::to_string(I));
    X[29] = FP = findReg(*TRI, "FP");
    X[30] = findReg(*TRI, "LR");
    SP = findReg(*TRI, "SP");
    XZR = findReg(*TRI, "XZR");
    G = X[28];
    if (!MFI->hasCalls())
      return false;
    RootFI.clear();
    for (int FI = MFI->getObjectIndexBegin(), FE = MFI->getObjectIndexEnd(); FI != FE; ++FI)
      if (!MFI->isDeadObjectIndex(FI) && MFI->getObjectSize(FI) == 8)
        if (const AllocaInst *AI = MFI->getObjectAllocation(FI))
          if (goc::isCopiedRoot(AI))
            RootFI[AI] = FI;

    CSRSlots.clear();
    int LRSlot = -1;
    for (const CalleeSavedInfo &CS : MFI->getCalleeSavedInfo())
      if (!CS.isSpilledToReg()) {
        CSRSlots.insert(CS.getFrameIdx());
        if (CS.getReg() == X[30])
          LRSlot = CS.getFrameIdx();
      }
    for (int FI = 0, FE = MFI->getObjectIndexEnd(); FI != FE; ++FI)
      if (!MFI->isDeadObjectIndex(FI) && MFI->getStackID(FI) == TargetStackID::Default &&
          MFI->getObjectOffset(FI) + (int64_t)MFI->getObjectSize(FI) > -8 &&
          FI != LRSlot)
        report_fatal_error("goc: " + MF.getName() + ": entry SP - 8 does not hold x30");
    // Pointer arguments in x0-x7 have no arganchor slot (goc-reanchor,
    // goc::a64ArgXReg): the caller may have passed an address in its own
    // frame, so they are possible frame addresses from entry. So are the
    // integers a small struct is passed as.
    uint64_t Ptrs = 0, Words = 0;
    goc::a64EntryRegs(MF.getFunction(), Ptrs, Words);
    uint32_t EntryRegs = 0;
    for (unsigned R = 0; R < 8; ++R)
      if (((Ptrs | Words) >> R & 1) && MF.front().isLiveIn(X[R]))
        EntryRegs |= 1u << R;

    DenseMap<const MachineBasicBlock *, State> Out;
    ReversePostOrderTraversal<MachineFunction *> RPO(&MF);
    auto inState = [&](const MachineBasicBlock *MBB) {
      State In;
      if (MBB == &MF.front())
        In.Regs = EntryRegs;
      for (const MachineBasicBlock *P : MBB->predecessors()) {
        auto It = Out.find(P);
        if (It != Out.end())
          In.join(It->second);
      }
      return In;
    };
    for (bool Changed = true; Changed;) {
      Changed = false;
      for (MachineBasicBlock *MBB : RPO) {
        State S = inState(MBB);
        for (const MachineInstr &MI : *MBB)
          step(MI, S);
        auto It = Out.find(MBB);
        if (It == Out.end() || It->second != S) {
          Out[MBB] = S;
          Changed = true;
        }
      }
    }

    // Phase 1: the repair each call needs, from the fixed point. Phase 2
    // edits the code (and splits blocks), so nothing is analysed after it.
    struct Site {
      MachineInstr *Call;
      SmallVector<unsigned, 8> Regs;
      SmallVector<int, 4> Slots;
      SmallVector<std::pair<unsigned, std::pair<int, int64_t>>, 4> Reloads;
    };
    std::vector<Site> Sites;
    // Only callee-saved registers this function saves (it uses them) are
    // repaired. The others still hold the caller's values: a goc caller
    // repairs those after its own call, and Go keeps nothing in x19-x27
    // across calls.
    uint32_t Saved = 0;
    for (const CalleeSavedInfo &CS : MFI->getCalleeSavedInfo()) {
      int I = xIndex(CS.getReg());
      if (I >= 19 && I <= 27)
        Saved |= 1u << I;
    }
    for (MachineBasicBlock &MBB : MF) {
      DenseMap<const MachineInstr *, SmallVector<unsigned, 8>> LiveCSR;
      LivePhysRegs Live(*TRI);
      Live.addLiveOuts(MBB);
      for (MachineInstr &MI : llvm::reverse(MBB)) {
        if (MI.isCall() && MI.getOpcode() != TargetOpcode::STACKMAP)
          for (unsigned I = 19; I <= 27; ++I)
            if ((Saved >> I & 1) && Live.contains(X[I]))
              LiveCSR[&MI].push_back(I);
        Live.stepBackward(MI);
      }
      State S = inState(&MBB);
      for (MachineInstr &Call : MBB) {
        State Before = S;
        step(Call, S);
        if (!Call.isCall() || Call.getOpcode() == TargetOpcode::STACKMAP)
          continue;
        Site St{&Call, {}, {}, {}};
        for (unsigned I : LiveCSR.lookup(&Call)) {
          auto R = Before.Root.find(I);
          if (R != Before.Root.end())
            St.Reloads.push_back({I, R->second}); // the slot already moved with the stack
          else
            // Any other live callee-saved register may hold a stack address:
            // derived from SP/FP here, or loaded from memory (a pointer the
            // caller passed, s->stack_buf, a saved backtrack pointer). The
            // range check below only moves values inside the old stack.
            St.Regs.push_back(I);
        }
        St.Slots.assign(Before.Slots.begin(), Before.Slots.end());
        if (!St.Regs.empty() || !St.Slots.empty() || !St.Reloads.empty())
          Sites.push_back(std::move(St));
      }
    }

    struct Repair {
      MachineBasicBlock *MBB, *Fix, *Cont;
      DebugLoc DL;
    };
    std::vector<Repair> Repairs;
    const int64_t Frame = MFI->getStackSize();
    for (Site &St : Sites) {
      MachineInstr &Call = *St.Call;
      MachineBasicBlock &MBB = *Call.getParent();
      DebugLoc DL = Call.getDebugLoc();
      // Recompute a root-derived register: reg = *slot + Add, inserted before
      // At (load, then add). Returns the last instruction inserted.
      auto Reload = [&](MachineBasicBlock::iterator At, unsigned R, int RootFIx,
                        int64_t Add) -> MachineInstr * {
        MachineInstr *Last =
            slotAccess(MBB, At, DL, "LDRXui", X[R], Frame + MFI->getObjectOffset(RootFIx), X[R]);
        Last->addMemOperand(MF, MF.getMachineMemOperand(
            MachinePointerInfo::getFixedStack(MF, RootFIx), MachineMemOperand::MOLoad, 8, Align(8)));
        if (Add != 0) {
          uint64_t Mag = Add < 0 ? -Add : Add;
          if (Mag > 0xFFF && (Mag & 0xFFF || Mag > 0xFFF000))
            report_fatal_error("goc: " + MF.getName() + ": root-derived offset out of range");
          unsigned Sh = Mag > 0xFFF ? 12 : 0;
          Last = BuildMI(MBB, At, DL, TII->get(op(Add < 0 ? "SUBXri" : "ADDXri")), X[R])
                     .addReg(X[R])
                     .addImm(Mag >> Sh)
                     .addImm(Sh);
        }
        return Last;
      };
      // Without a repair to guard, recompute root-derived registers right
      // after the call, on every path: the slot is right whether or not the
      // stack moved. With one, they are recomputed in the repair block below:
      // the slot only changes when the stack moves (copystack rewrites it),
      // so on the hot path the register still equals *slot + Add.
      if (St.Regs.empty() && St.Slots.empty()) {
        auto At = std::next(Call.getIterator());
        for (auto &RL : St.Reloads)
          Reload(At, RL.first, RL.second.first, RL.second.second);
        continue;
      }
      if (MFI->getMaxCallFrameSize() < 16)
        report_fatal_error("goc: " + MF.getName() + ": no LR area for the frame-address repair");
      // A scratch the call does not read: x9-x17 are dead across it.
      Register Tmp;
      for (unsigned I : {16u, 17u, 9u, 10u, 11u, 12u, 13u, 14u, 15u}) {
        bool Used = false;
        for (const MachineOperand &O : Call.operands())
          if (O.isReg() && O.getReg() && TRI->regsOverlap(O.getReg(), X[I]) && O.isUse())
            Used = true;
        if (!Used) {
          Tmp = X[I];
          break;
        }
      }
      BuildMI(MBB, Call.getIterator(), DL, TII->get(op("ADDXri")), Tmp).addReg(SP).addImm(0).addImm(0);
      BuildMI(MBB, Call.getIterator(), DL, TII->get(op("STRXui"))).addReg(Tmp).addReg(SP).addImm(1);
      // Right after the call:
      //   old = [sp+8]; delta = sp - old; b.ne fix       (cold: the stack moved)
      //   cont: ...
      //   fix (out of line): rebase every candidate inside [old, old.hi); b cont
      auto At = std::next(Call.getIterator());
      auto Emit = [&](StringRef Op) { return BuildMI(MBB, At, DL, TII->get(op(Op))); };
      Register Old = X[9], Delta = X[16], OldHi = X[17], Adj = X[10], V = X[11];
      Emit("LDRXui").addReg(Old, RegState::Define).addReg(SP).addImm(1); // old SP
      Emit("ADDXri").addReg(Delta, RegState::Define).addReg(SP).addImm(0).addImm(0);
      MachineInstr *Check = Emit("SUBSXrs").addReg(Delta, RegState::Define).addReg(Delta).addReg(Old).addImm(0);
      Emit("LDRXui").addReg(OldHi, RegState::Define).addReg(G).addImm(1); // g.stack.hi
      MachineInstr *LastFix =
          Emit("SUBXrs").addReg(OldHi, RegState::Define).addReg(OldHi).addReg(Delta).addImm(0);
      auto Fix = [&](Register R) {
        Emit("ADDXrs").addReg(Adj, RegState::Define).addReg(R).addReg(Delta).addImm(0);
        Emit("SUBSXrs").addReg(XZR, RegState::Define).addReg(R).addReg(Old).addImm(0);
        Emit("CCMPXr").addReg(R).addReg(OldHi).addImm(2).addImm(/*HS*/ 2);
        return Emit("CSELXr").addReg(R, RegState::Define).addReg(Adj).addReg(R).addImm(/*LO*/ 3).getInstr();
      };
      for (unsigned I : St.Regs)
        LastFix = Fix(X[I]);
      for (int FI : St.Slots) {
        int64_t Off = Frame + MFI->getObjectOffset(FI); // from SP
        slotAccess(MBB, At, DL, "LDRXui", V, Off, V);
        Fix(V);
        LastFix = slotAccess(MBB, At, DL, "STRXui", V, Off, Adj);
      }
      for (auto &RL : St.Reloads)
        LastFix = Reload(At, RL.first, RL.second.first, RL.second.second);
      // MBB: ...Check | FixBB: First..LastFix | Cont: the rest.
      MachineBasicBlock *Cont;
      if (std::next(LastFix->getIterator()) == MBB.end()) {
        // Nothing follows in this block: Cont is a new empty block that falls
        // through to where MBB did.
        Cont = MF.CreateMachineBasicBlock(MBB.getBasicBlock());
        MF.insert(std::next(MBB.getIterator()), Cont);
        Cont->transferSuccessorsAndUpdatePHIs(&MBB);
        MBB.addSuccessor(Cont);
        LivePhysRegs LPR;
        computeAndAddLiveIns(LPR, *Cont);
      } else {
        Cont = MBB.splitAt(*LastFix, /*UpdateLiveIns=*/true);
      }
      MachineBasicBlock *FixBB = MBB.splitAt(*Check, /*UpdateLiveIns=*/true);
      if (Cont == &MBB || FixBB == &MBB)
        report_fatal_error("goc: " + MF.getName() + ": could not split after a call for the repair");
      MBB.addSuccessor(Cont);
      Repairs.push_back({&MBB, FixBB, Cont, DL});
    }
    if (Repairs.empty())
      return !Sites.empty();
    // Layout. The repair runs only after the stack moved, so it goes out of
    // line: the hot path falls through to Cont, and each FixBB moves to the
    // end of the function (still before the morestack stub GocStackCheck
    // appends later, so inside the body's pcsp range) and branches back.
    // B.cond reaches +-1MiB; a function that could exceed that keeps the
    // inline layout.
    uint64_t Bytes = 0;
    for (const MachineBasicBlock &B : MF)
      for (const MachineInstr &MI : B)
        Bytes += TII->getInstSizeInBytes(MI);
    bool OutOfLine = Bytes + 4 * Repairs.size() < (1u << 20) - (64u << 10);
    for (const Repair &R : Repairs) {
      if (!OutOfLine) {
        BuildMI(R.MBB, R.DL, TII->get(op("Bcc"))).addImm(/*EQ*/ 0).addMBB(R.Cont);
        continue;
      }
      BuildMI(R.MBB, R.DL, TII->get(op("Bcc"))).addImm(/*NE*/ 1).addMBB(R.Fix);
      R.Fix->moveAfter(&MF.back());
      BuildMI(R.Fix, R.DL, TII->get(op("B"))).addMBB(R.Cont);
    }
    return true;
  }
};
char GocA64FrameAddrFix::ID = 0;

} // namespace

FunctionPass *goc::createA64FrameAddrFixPass() { return new GocA64FrameAddrFix(); }
FunctionPass *goc::createA64CallFramePass() { return new GocA64CallFrame(); }
FunctionPass *goc::createA64SaveOrderPass() { return new GocA64SaveOrder(); }
FunctionPass *goc::createA64SaveLRPass() { return new GocA64SaveLR(); }
