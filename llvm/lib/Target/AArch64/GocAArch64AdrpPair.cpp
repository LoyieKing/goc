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
// no value. An original ADRP left without a reader is deleted; one still
// read (spilled at -O0) and not followed by its low-12 user gets an
// `add :lo12:` after it, so it holds the full address and Go can relocate it.
//
// Go has no pair relocation for a 128-bit load or store (LDST128). Those
// become `adrp base, sym; add base, base, :lo12:sym; ldr/str q, [base]`. The
// base then holds the full address instead of the page; every later low-12
// user of it gets its own ADRP from this pass, so none reads it as a page.
//
//===----------------------------------------------------------------------===//
#include "Goc/AArch64Frame.h"

#include "llvm/ADT/PostOrderIterator.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/CodeGen/LivePhysRegs.h"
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

// Reg is read on some path after I before it is redefined. The successors'
// live-in lists predate this pass (each reader now has its own ADRP), so the
// CFG is walked instead. A path ends at a block without successors: a return
// (its implicit uses are the result registers, seen as reads), a call that
// does not return, or a trap. A computed goto lists every target as a
// successor.
bool readLater(MachineBasicBlock &MBB, MachineBasicBlock::iterator I, Register Reg,
               const TargetRegisterInfo &TRI) {
  SmallPtrSet<const MachineBasicBlock *, 16> Seen;
  SmallVector<std::pair<MachineBasicBlock *, MachineBasicBlock::iterator>, 16> Work;
  Work.push_back({&MBB, std::next(I)});
  while (!Work.empty()) {
    auto [B, J] = Work.pop_back_val();
    bool Killed = false;
    for (auto E = B->end(); J != E; ++J) {
      if (J->isDebugInstr())
        continue;
      if (J->readsRegister(Reg, &TRI))
        return true;
      if (J->modifiesRegister(Reg, &TRI)) {
        Killed = true;
        break;
      }
    }
    if (Killed)
      continue;
    for (MachineBasicBlock *S : B->successors())
      if (Seen.insert(S).second)
        Work.push_back({S, S->begin()});
  }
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
    // One still read but not paired with the instruction after it only
    // feeds copies and spills (at -O0 the fast allocator spills the page
    // and reloads it before each user, which now has its own ADRP), so no
    // one reads it as a page any more: give it its low-12 half, which Go
    // can relocate, as the LDST128 case does.
    for (MachineInstr *MI : Originals) {
      MachineBasicBlock &MBB = *MI->getParent();
      Register R = MI->getOperand(0).getReg();
      if (!readLater(MBB, MI->getIterator(), R, TRI)) {
        MI->eraseFromParent();
        Changed = true;
        continue;
      }
      const MachineOperand &Page = MI->getOperand(1);
      auto Next = std::next(MI->getIterator());
      while (Next != MBB.end() && Next->isMetaInstruction())
        ++Next;
      bool Paired = false;
      if (Next != MBB.end() && !Next->isBundle() && !Next->isInlineAsm())
        for (unsigned Idx = 1, N = Next->getNumOperands(); Idx < N; ++Idx) {
          const MachineOperand &Off = Next->getOperand(Idx);
          const MachineOperand &Base = Next->getOperand(Idx - 1);
          if (isPageOff(Off) && Base.isReg() && Base.getReg() == R && sameTarget(Page, Off)) {
            Paired = true;
            break;
          }
        }
      if (Paired)
        continue;
      MachineOperand Off = Page;
      Off.setTargetFlags((Page.getTargetFlags() & ~MOFragment) | MOPageOff | MONC);
      BuildMI(MBB, Next, MI->getDebugLoc(), TII.get(ADDXri), R).addReg(R).add(Off).addImm(0);
      Changed = true;
    }
    // The page registers are no longer live across blocks: refresh the
    // live-in lists, which GocA64FrameAddrFix (run next) reads.
    if (Changed) {
      SmallVector<MachineBasicBlock *, 64> Blocks;
      for (MachineBasicBlock *B : post_order(&MF))
        Blocks.push_back(B);
      fullyRecomputeLiveIns(Blocks);
    }
    return Changed;
  }
};

char GocA64AdrpPair::ID = 0;

} // namespace

FunctionPass *goc::createA64AdrpPairPass() { return new GocA64AdrpPair(); }
