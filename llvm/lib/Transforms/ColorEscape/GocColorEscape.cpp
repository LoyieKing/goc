//===- GocColorEscape.cpp - pointer color + escape analysis ---------------===//
// Frontend vertical slice: refine auto_ptr, encode stack pointers stored in
// cptr T* slots as uptr, and annotate IR for later backend hooks.
//===----------------------------------------------------------------------===//
//
// The pass is split by phase; Goc/Internal/ColorEscape.h holds the shared state:
//   CERewrite.cpp   implicit uptr encodes/decodes and guarded returns
//   CECheck.cpp     escape/mix checks, metadata, formals, default color
//   CEGptr.cpp      writes into Go memory take the write barrier
//   CEGoFunc.cpp    calls through Go func values (gptr function pointers)
//   lib/Analysis/GocColor: ColorAnalysis.cpp (seeding, propagation) and
//   ColorPrinter.cpp (the print<goc-color> table)

#include "Goc/Internal/ColorEscape.h"
#include "Goc/ColorEscape.h"

using namespace llvm;
using namespace goc::ce;

int goc::runColorEscape(Module &M, raw_ostream *Report) {
  // Register goc metadata kinds up front: printed attachment order follows
  // kind IDs, and later passes would otherwise register them in DenseMap
  // (pointer-hash) order, making the output IR nondeterministic.
  for (const char *Kind : {"goc.color", "goc.prov", "goc.uptr_encoded", "goc.dynscope"})
    M.getContext().getMDKindID(Kind);
  unsigned DynamicAllocas = lowerDynamicAllocas(M);
  ColorEscapeState S;
  auto analyze = [&] {
    seedAnnotations(M, S);
    seedProducers(M, S);
    proveStackOnlyFormals(M, S);
    applyDefaultPtrColor(M, S);
    for (Function &F : M) {
      if (F.isDeclaration())
        continue;
      propagate(F, S);
    }
    while (adoptGptrDefaultSlots(M, S))
      for (Function &F : M)
        if (!F.isDeclaration())
          propagate(F, S);
  };
  analyze();

  // The shadow stack (docs/design/shadow-stack.md): the locals whose address
  // escapes move off the goroutine stack first, then the colors are worked
  // out again on that IR. A shadow local's address is a cptr, so no store
  // needs the uptr encoding: a stack address that still reaches the heap is
  // an error of checkEscapesAndMix.
  bool Shadow = shadowStackEnabled() && !Report;
  ShadowStats ShadowS;
  if (Shadow) {
    ShadowS = promoteShadowAllocas(M, S);
    SmallVector<Diagnostic, 8> Diags = std::move(S.Diags);
    unsigned Errors = S.ErrorCount;
    S = ColorEscapeState();
    S.Diags = std::move(Diags);
    S.ErrorCount = Errors;
    analyze();
  }

  // --no-shadow-stack: a stack address stored to a cptr slot is encoded as a
  // uptr. A decoded uptr can be assigned to a different cptr field,
  // promoting its storage in turn. Continue until every newly encoded slot's
  // loads have also been decoded; a fixed two-pass sequence silently
  // returned encoded words.
  unsigned EncodedStores = 0, DecodedLoads = 0;
  while (!Shadow) {
    unsigned NewEncoded = encodeEscapingSptrStores(M, S);
    unsigned NewDecoded = decodeAutoUptrLoads(M, S);
    EncodedStores += NewEncoded;
    DecodedLoads += NewDecoded;
    if (NewEncoded == 0 && NewDecoded == 0)
      break;
    for (Function &F : M) {
      if (!F.isDeclaration())
        propagate(F, S);
    }
  }
  unsigned FoldedReencodes = Shadow ? 0 : foldReencodedDecodes(M, S);
  unsigned GuardedReturns = Shadow ? 0 : guardDynamicUptrReturns(M, S);
  for (Function &F : M) {
    if (F.isDeclaration())
      continue;
    checkEscapesAndMix(F, S);
  }
  for (Function &F : M) {
    if (F.isDeclaration())
      continue;
    propagate(F, S);
  }
  attachMetadata(M, S);
  unsigned GoFuncCalls = lowerGoFuncCalls(M, S);
  unsigned GoWrites = lowerGoMemoryWrites(M, S);

  if (Report) {
    emitColorReport(M, S, *Report);
    return (int)S.ErrorCount;
  }
  errs() << "goc-color-escape: summary: " << S.ErrorCount
         << " error(s), scoped dynamic allocas=" << DynamicAllocas
         << ", implicit uptr stores=" << EncodedStores
         << ", decoded pointer loads=" << DecodedLoads
         << ", guarded returns=" << GuardedReturns
         << ", folded re-encodes=" << FoldedReencodes
         << ", go-memory writes=" << GoWrites
         << ", go func calls=" << GoFuncCalls;
  if (ShadowS.Functions || ShadowS.PinnedEscaping)
    errs() << ", shadow locals=" << ShadowS.Locals << " in " << ShadowS.Functions
           << " function(s), pinned escaping=" << ShadowS.PinnedEscaping
           << ", sunk frames=" << ShadowS.Sunk;
  errs() << " in module '"
         << M.getModuleIdentifier() << "'\n";
  return (int)S.ErrorCount;
}
