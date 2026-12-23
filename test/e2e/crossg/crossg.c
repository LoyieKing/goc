/* Cross-goroutine use of a C local's address (docs/language.md §8.3).
 * cg_hold keeps addresses of its own locals in C globals and lets Go run
 * cg_peek. They are on the shadow stack (the default), so another goroutine
 * reads them (docs/design/shadow-stack.md). With --no-shadow-stack they are
 * uptr tagged with the owning goroutine: on the same goroutine, after the
 * stack moved, the globals decode to the moved locals; on another goroutine
 * the decode is FATAL instead of reading whatever lies at the other stack's
 * hi plus the offset. The explicit sptr API is checked on the way. */
#define GOC_UPTR_NO_DEPRECATE /* exercises the obsolete explicit sptr API */
#include "goc.h"
#include "goc_uptr.h"
#include <stdint.h>

__go_extern("main.cgHandoff") int64_t cg_handoff(int64_t mode);

int64_t *cg_shared;
struct {
  int64_t *top;
  int64_t depth;
} cg_ctx;

int64_t cg_hold(int64_t mode) {
  int64_t local[4];
  local[0] = 11;
  local[1] = 22;
  local[2] = 33;
  local[3] = 44;
  cg_shared = &local[1];
  cg_ctx.top = &local[3];
  cg_ctx.depth = mode;
  int64_t r = cg_handoff(mode);
  int64_t ok = *cg_shared == 22 && *cg_ctx.top == 44;
  cg_shared = 0;
  cg_ctx.top = 0;
  return ok ? r : -1;
}

int64_t cg_peek(void) { return *cg_shared + *cg_ctx.top; }

/* The explicit-hi API names the stack itself: its words are not tagged and
 * decode on any goroutine given the right hi. Current-g words decode with
 * the explicit API too. Returns 0 or the failing line.
 *
 * hi is stale once the stack moves, and at -O0 the helpers are calls: a move
 * in goc_uptr_from_sptr_hi's prologue leaves it &x at the new place and the
 * old hi, which is FATAL as it should be. The runtime that moves stacks all
 * the time (moving) does that a few times in a hundred, so skip it there;
 * inlined helpers have no call between reading hi and using it. */
int64_t cg_explicit(int64_t moving) {
#ifndef __OPTIMIZE__
  if (moving)
    return 0;
#endif
  int64_t x = 7;
  uintptr_t hi;
  goc_uptr u, v;
  bool cur, named;
  do {
    hi = goc_stack_hi();
    u = goc_uptr_from_sptr_hi(&x, hi);
    cur = (int64_t *)goc_uptr_as_sptr(u) == &x;
    v = goc_uptr_from_sptr(&x);
    named = (int64_t *)goc_uptr_as_sptr_hi(v, hi) == &x;
  } while (goc_stack_hi() != hi);
  if (!cur)
    return __LINE__;
  if (!named)
    return __LINE__;
  if (!goc_uptr_is_stack_encoded(u) || !goc_uptr_is_stack_encoded(v))
    return __LINE__;
  return 0;
}
