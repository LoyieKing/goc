//===- GocAArch64Frame.cpp - LR at 0(RSP) for Go's arm64 unwinder --------===//
//
// See Goc/AArch64Frame.h.
//
//===----------------------------------------------------------------------===//
#include "GocAArch64Names.h"
#include "Goc/AArch64Frame.h"

#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/CodeGen/TargetInstrInfo.h"
#include "llvm/CodeGen/TargetRegisterInfo.h"
#include "llvm/CodeGen/TargetSubtargetInfo.h"
#include "llvm/IR/Function.h"
#include "llvm/Support/ErrorHandling.h"

using namespace llvm;
using namespace goc::a64;

namespace {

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

} // namespace

FunctionPass *goc::createA64CallFramePass() { return new GocA64CallFrame(); }
FunctionPass *goc::createA64SaveOrderPass() { return new GocA64SaveOrder(); }
FunctionPass *goc::createA64SaveLRPass() { return new GocA64SaveLR(); }
