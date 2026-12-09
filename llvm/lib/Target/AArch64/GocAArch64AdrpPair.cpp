//===- GocAArch64AdrpPair.cpp - every low-12 reference right after its ADRP ===//
//
// See Goc/AArch64Frame.h (createA64AdrpPairPass).
//
// LLVM shares an ADRP between several low-12 users, hoists it, or schedules
// it away from its user. The converter then has to give the ADRP and the
// low-12 half separate Go relocations (R_ARM64_PCREL, R_ARM64_LDSTn), and Go
// resolves those itself from its own layout, even when an external linker
// lays out the final image (darwin/arm64 with cgo): the address comes out
// wrong. An ADRP immediately followed by its low-12 instruction maps to one
// Go pair relocation (R_ADDRARM64, R_ARM64_PCREL_LDSTn) that both Go and the
// external linker resolve.
//
// So before every low-12 instruction whose previous instruction is not the
// ADRP of its symbol, insert `adrp base, sym` again. The base register already
// holds that page (that is what the low-12 form means), so the copy changes
// no value. An original ADRP left without a reader is deleted.
//
// Go has no pair relocation for a 128-bit load or store (LDST128). Those
// become `adrp base, sym; add base, base, :lo12:sym; ldr/str q, [base]`. The
// base then holds the full address instead of the page; every later low-12
// user of it gets its own ADRP from this pass, so none reads it as a page.
//
//===----------------------------------------------------------------------===//
#include "Goc/AArch64Frame.h"

#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/CodeGen/TargetInstrInfo.h"
#include "llvm/CodeGen/TargetRegisterInfo.h"
#include "llvm/CodeGen/TargetSubtargetInfo.h"
#include "llvm/Support/ErrorHandling.h"

using namespace llvm;

namespace {

// AArch64II operand flags (AArch64BaseInfo.h), not visible to out-of-tree
// code: the fragment field and the no-check bit.
constexpr unsigned MOFragment = 0x7, MOPage = 1, MOPageOff = 2, MONC = 0x20;

bool isPageOff(const MachineOperand &MO) {
  return (MO.isGlobal() || MO.isSymbol() || MO.isCPI() || MO.isJTI() || MO.isBlockAddress() ||
          MO.isMCSymbol()) &&
         (MO.getTargetFlags() & MOFragment) == MOPageOff;
}

// Same target as Page (an ADRP operand) and Off (a low-12 operand).
bool sameTarget(const MachineOperand &Page, const MachineOperand &Off) {
  if (Page.getType() != Off.getType())
    return false;
  if ((Page.getTargetFlags() & ~(MOFragment | MONC)) != (Off.getTargetFlags() & ~(MOFragment | MONC)))
    return false;
  switch (Page.getType()) {
  case MachineOperand::MO_GlobalAddress:
    return Page.getGlobal() == Off.getGlobal() && Page.getOffset() == Off.getOffset();
  case MachineOperand::MO_ExternalSymbol:
    return StringRef(Page.getSymbolName()) == Off.getSymbolName() && Page.getOffset() == Off.getOffset();
  case MachineOperand::MO_ConstantPoolIndex:
    return Page.getIndex() == Off.getIndex() && Page.getOffset() == Off.getOffset();
  case MachineOperand::MO_JumpTableIndex:
    return Page.getIndex() == Off.getIndex();
  case MachineOperand::MO_BlockAddress:
    return Page.getBlockAddress() == Off.getBlockAddress() && Page.getOffset() == Off.getOffset();
  case MachineOperand::MO_MCSymbol:
    return Page.getMCSymbol() == Off.getMCSymbol() && Page.getOffset() == Off.getOffset();
  default:
    return false;
  }
}

MachineBasicBlock::iterator prevReal(MachineBasicBlock &MBB, MachineBasicBlock::iterator I) {
  while (I != MBB.begin()) {
    --I;
    if (!I->isMetaInstruction())
      return I;
  }
  return MBB.end();
}

// Reg is read after I before it is redefined (in this block, or live into a
// successor).
bool readLater(MachineBasicBlock &MBB, MachineBasicBlock::iterator I, Register Reg,
               const TargetRegisterInfo &TRI) {
  for (auto J = std::next(I), E = MBB.end(); J != E; ++J) {
    if (J->isDebugInstr())
      continue;
    if (J->readsRegister(Reg, &TRI))
      return true;
    if (J->modifiesRegister(Reg, &TRI))
      return false;
  }
  for (MachineBasicBlock *S : MBB.successors())
    for (MCRegAliasIterator A(Reg, &TRI, true); A.isValid(); ++A)
      if (S->isLiveIn(*A))
        return true;
  return false;
}

struct GocA64AdrpPair : MachineFunctionPass {
  static char ID;
  GocA64AdrpPair() : MachineFunctionPass(ID) {}
  StringRef getPassName() const override { return "goc arm64 ADRP next to its low-12 use"; }

  bool runOnMachineFunction(MachineFunction &MF) override {
    const TargetInstrInfo &TII = *MF.getSubtarget().getInstrInfo();
    const TargetRegisterInfo &TRI = *MF.getSubtarget().getRegisterInfo();
    unsigned ADRP = ~0u, ADDXri = ~0u, LDRQui = ~0u, STRQui = ~0u;
    for (unsigned I = 0, E = TII.getNumOpcodes(); I < E; ++I) {
      StringRef N = TII.getName(I);
      if (N == "ADRP")
        ADRP = I;
      else if (N == "ADDXri")
        ADDXri = I;
      else if (N == "LDRQui")
        LDRQui = I;
      else if (N == "STRQui")
        STRQui = I;
    }
    if (ADRP == ~0u || ADDXri == ~0u || LDRQui == ~0u || STRQui == ~0u)
      report_fatal_error("goc: AArch64 ADRP/ADDXri/LDRQui/STRQui opcodes not found");
    if (!MF.getRegInfo().tracksLiveness())
      report_fatal_error("goc: ADRP pairing needs post-RA liveness in " + MF.getName());

    bool Changed = false;
    SmallVector<MachineInstr *, 16> Originals;
    for (MachineBasicBlock &MBB : MF) {
      for (auto I = MBB.begin(), E = MBB.end(); I != E; ++I) {
        if (I->isBundle() || I->isInlineAsm())
          continue;
        if (I->getOpcode() == ADRP) {
          Originals.push_back(&*I);
          continue;
        }
        for (unsigned Idx = 1, N = I->getNumOperands(); Idx < N; ++Idx) {
          const MachineOperand &Off = I->getOperand(Idx);
          if (!isPageOff(Off))
            continue;
          const MachineOperand &Base = I->getOperand(Idx - 1);
          if (!Base.isReg() || !Base.getReg().isPhysical())
            report_fatal_error("goc: low-12 reference without a base register in " + MF.getName());
          MachineOperand Page = Off;
          Page.setTargetFlags((Off.getTargetFlags() & ~(MOFragment | MONC)) | MOPage);
          if (I->getOpcode() == LDRQui || I->getOpcode() == STRQui) {
            Register B = Base.getReg();
            BuildMI(MBB, I, I->getDebugLoc(), TII.get(ADRP), B).add(Page);
            BuildMI(MBB, I, I->getDebugLoc(), TII.get(ADDXri), B).addReg(B).add(Off).addImm(0);
            I->getOperand(Idx).ChangeToImmediate(0);
            Changed = true;
            break;
          }
          auto P = prevReal(MBB, I);
          if (P != MBB.end() && P->getOpcode() == ADRP && P->getOperand(0).getReg() == Base.getReg() &&
              sameTarget(P->getOperand(1), Off))
            break;
          BuildMI(MBB, I, I->getDebugLoc(), TII.get(ADRP), Base.getReg()).add(Page);
          Changed = true;
          break;
        }
      }
    }
    // An original ADRP whose readers all got their own copy is dead now.
    for (MachineInstr *MI : Originals) {
      MachineBasicBlock &MBB = *MI->getParent();
      if (!readLater(MBB, MI->getIterator(), MI->getOperand(0).getReg(), TRI)) {
        MI->eraseFromParent();
        Changed = true;
      }
    }
    return Changed;
  }
};

char GocA64AdrpPair::ID = 0;

} // namespace

FunctionPass *goc::createA64AdrpPairPass() { return new GocA64AdrpPair(); }
