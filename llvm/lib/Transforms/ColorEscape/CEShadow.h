//===- CEShadow.h - shadow-stack classification, shared ------------===//
//
// CEShadowClassify.cpp decides which locals move (docs/design/shadow-stack.md
// §4); CEShadow.cpp moves them (§5).

#ifndef GOC_CESHADOW_H
#define GOC_CESHADOW_H

#include "Goc/Internal/ColorEscape.h"

namespace goc::ce {

struct ShadowClasses {
  // Candidates: static entry-block allocas, byval formals and the
  // result buffer (sret).
  DenseSet<Value *> Local;
  // Their address may escape.
  DenseSet<Value *> Dangerous;
  // A pointer stored into them may escape.
  DenseSet<Value *> Contents;
  // They must stay on the Go stack (§4.4), and why.
  DenseSet<Value *> Pinned;
  enum Why : unsigned {
    DynScope = 1,     // the dynamic-alloca scope slot
    GoPointers = 2,   // holds Go pointers
    VaList = 4,       // a va_list: points at the frame's argument area
    ExplicitSptr = 8, // given to the explicit sptr API
    GoResult = 16,    // a __go_extern result buffer holding pointers
  };
  DenseMap<Value *, unsigned> PinWhy;
  // Their address is returned (directly or through local slots).
  DenseSet<Value *> ReturnedLocals;
};

ShadowClasses classifyShadow(Module &M, ColorEscapeState &S);

} // namespace goc::ce

#endif
