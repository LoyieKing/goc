//===- CEShadow.h - shadow-stack classification, shared ------------===//
//
// CEShadowClassify.cpp decides which locals move (docs/design/shadow-stack.md
// §4); CEShadow.cpp moves them (§5).

#ifndef GOC_CESHADOW_H
#define GOC_CESHADOW_H

#include "Goc/Internal/ColorEscape.h"

namespace goc::ce {

struct ShadowClasses {
  // Candidates: static entry-block allocas and byval formals.
  DenseSet<Value *> Local;
  // Their address may escape.
  DenseSet<Value *> Dangerous;
  // A pointer stored into them may escape.
  DenseSet<Value *> Contents;
  // They must stay on the Go stack (§4.4).
  DenseSet<Value *> Pinned;
};

ShadowClasses classifyShadow(Module &M, ColorEscapeState &S);

} // namespace goc::ce

#endif
