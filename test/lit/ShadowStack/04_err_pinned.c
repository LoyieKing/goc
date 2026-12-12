/* FAIL: locals that must stay on the goroutine stack (docs/design/
 * shadow-stack.md §4.4) and whose address escapes (§9). */
#include "goc.h"
#include <stdarg.h>
#include <stdint.h>

extern void ext(void *);

struct gholder { gptr(int64_t) p; int64_t n; };

// The collector does not scan the shadow stack.
// CHECK: error: address of local 'h' ({{.*}}04_err_pinned.c:[[@LINE+3]]) escapes, but it holds Go pointers
// CHECK-NEXT: at: {{.*}}alloca
void go_pointer_field(gptr(int64_t) p) {
  struct gholder h;
  h.p = p;
  h.n = 1;
  ext(&h);
}

// A va_list given to a v-function stays on the goroutine stack: no error.
void keep_va(int n, ...) {
  va_list ap;
  va_start(ap, n);
  ext(&ap);
  va_end(ap);
}

// Not escaping: no error.
// CHECK-NOT: error:
// CHECK: summary: 1 error(s)
int64_t local_only(gptr(int64_t) p) {
  struct gholder h;
  h.p = p;
  return *h.p;
}

// RUN: %goc-clang-ll -target x86_64-linux-gnu -g -o %t.ll %s
// RUN: not %goc-color-escape -default-ptr-color=cptr -goc-shadow-stack %t.ll -o %t.out.ll 2>&1 | FileCheck %s
