//===- GocAArch64Names.h - AArch64 opcodes and registers by name -*- C++ -*-===//
//
// The arm64 frame passes look opcodes and registers up in the target's own
// tables, so they need no private AArch64 headers.
//
//===----------------------------------------------------------------------===//
#ifndef GOC_LIB_TARGET_AARCH64_GOCAARCH64NAMES_H
#define GOC_LIB_TARGET_AARCH64_GOCAARCH64NAMES_H

#include "llvm/ADT/StringMap.h"
#include "llvm/CodeGen/TargetInstrInfo.h"
#include "llvm/CodeGen/TargetRegisterInfo.h"
#include "llvm/Support/ErrorHandling.h"

namespace goc::a64 {
using namespace llvm;

constexpr unsigned LRArea = 16; // LR word + pad, keeps SP 16-aligned

inline unsigned findOpcode(const TargetInstrInfo &TII, StringRef N) {
  static StringMap<unsigned> Cache;
  auto It = Cache.find(N);
  if (It != Cache.end())
    return It->second;
  for (unsigned I = 0, E = TII.getNumOpcodes(); I < E; ++I)
    if (TII.getName(I) == N)
      return Cache[N] = I;
  report_fatal_error("goc: AArch64 opcode " + Twine(N) + " not found");
}

inline Register findReg(const TargetRegisterInfo &TRI, StringRef N) {
  for (unsigned I = 1, E = TRI.getNumRegs(); I < E; ++I)
    if (StringRef(TRI.getName(I)) == N)
      return I;
  report_fatal_error("goc: AArch64 register " + Twine(N) + " not found");
}

} // namespace goc::a64

#endif
