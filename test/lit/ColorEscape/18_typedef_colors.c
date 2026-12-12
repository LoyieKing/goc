/* A color reaches the IR pass through a typedef as through the macro. A
 * goc_uptr / typedef'd uptr formal carries its color into the function, so
 * storing it into a uptr field checks clean (the formal is already encoded).
 * A typedef'd sptr local is not silently promoted into one (-DBAD, rejected
 * by Sema). */
#include "goc.h"

typedef sptr(int) sint;
typedef uptr(int) uint_u;

struct holder { uint_u u; goc_uptr raw; };
struct holder g_h;

void keep(uint_u u, goc_uptr raw) {
  g_h.u = u;
  g_h.raw = raw;
}

#ifdef BAD
void leak(void) {
  int x = 1;
  sint s = &x;
  g_h.u = s;
}
#endif

// RUN: %goc-clang-ll -o %t.ll %s
// RUN: %goc-color-escape -default-ptr-color=cptr %t.ll -o %t.color.ll 2>&1 | FileCheck --check-prefix=OK %s
// OK: summary: 0 error(s)
// RUN: not %goc-clang-ll -DBAD -o %t.bad.ll %s 2>&1 | FileCheck --check-prefix=BAD %s
// BAD: error: goc: sptr escape
// BAD: note: goc: value color here is 'sptr'
