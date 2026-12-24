//===- GocColorEscape.cpp - pointer color + escape analysis ---------------===//
// Frontend vertical slice: refine auto_ptr, move escaping C locals to the
// shadow stack, check the color contract, and annotate IR for later hooks.
//===----------------------------------------------------------------------===//
//
// The pass is split by phase; Goc/Internal/ColorEscape.h holds the shared state:
//   CERewrite.cpp   where a store goes (stack, escaping) and what a value names
//   CEShadow*.cpp   the shadow stack: which locals move, and moving them
//   CECheck.cpp     escape/mix checks, metadata, formals, default color
//   CEGptr.cpp      writes into Go memory take the write barrier
//   CEGoFunc.cpp    calls through Go func values (gptr function pointers)
//   lib/Analysis/GocColor: ColorAnalysis.cpp (seeding, propagation) and
//   ColorPrinter.cpp (the print<goc-color> table)

#include "Goc/Internal/ColorEscape.h"
#include "Goc/Internal/StackMap.h"
#include "Goc/ColorEscape.h"

using namespace llvm;
using namespace goc::ce;

int goc::runColorEscape(Module &M, raw_ostream *Report) {
  // Register goc metadata kinds up front: printed attachment order follows
  // kind IDs, and later passes would otherwise register them in DenseMap
  // (pointer-hash) order, making the output IR nondeterministic.
  for (const char *Kind : {"goc.color", "goc.prov", "goc.uptr_encoded", "goc.dynscope"})
    M.getContext().getMDKindID(Kind);
  goc::sm::markAddressWords(M);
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
  // escapes stand in for their shadow slots first, then the colors are worked
  // out again on that IR. A shadow local's address is a cptr, so no store
  // needs an encoding: a stack address that still reaches the heap is an
  // error of checkEscapesAndMix. goc-shadow-frames moves them after On.
  ShadowStats ShadowS = promoteShadowAllocas(M, S);
  {
    SmallVector<Diagnostic, 8> Diags = std::move(S.Diags);
    unsigned Errors = S.ErrorCount;
    S = ColorEscapeState();
    S.Diags = std::move(Diags);
    S.ErrorCount = Errors;
    analyze();
  }
  if (recolorStackSlots(M, S))
    for (Function &F : M)
      if (!F.isDeclaration())
        propagate(F, S);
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
  unsigned StoreChecks = insertStoreChecks(M);
  // The moving locals are allocas again until goc-shadow-frames.
  restoreShadowLocals(M, ShadowS.Deferred);

  if (Report) {
    emitColorReport(M, S, *Report);
    return (int)S.ErrorCount;
  }
  errs() << "goc-color-escape: summary: " << S.ErrorCount
         << " error(s), scoped dynamic allocas=" << DynamicAllocas
         << ", go-memory writes=" << GoWrites
         << ", go func calls=" << GoFuncCalls
         << ", shadow locals=" << ShadowS.Locals << " in " << ShadowS.Functions
         << " function(s), pinned escaping=" << ShadowS.PinnedEscaping;
  if (StoreChecks)
    errs() << ", stack store checks=" << StoreChecks;
  errs() << " in module '"
         << M.getModuleIdentifier() << "'\n";
  return (int)S.ErrorCount;
}
