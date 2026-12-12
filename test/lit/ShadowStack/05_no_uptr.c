/* Under the shadow stack no store needs the uptr encoding
 * (docs/design/shadow-stack.md §7): escaping locals are cptr after they
 * move, and the colors are worked out again on the moved IR. */
#include "goc.h"
#include "goc_uptr.h"
#include <stdarg.h>
#include <stdint.h>

struct frame { struct frame *prev; int v; };
struct rt { struct frame *top; void *opaque; struct mod *stack; } *rt;
struct mod { struct mod *prev; };
int64_t *gp;

// The QuickJS frame link: stored and read back plainly.
// CHECK-LABEL: define {{.*}}@push_frame(
// CHECK-NOT: goc_uptr
// CHECK: ret
int push_frame(int v) {
  struct frame sf;
  sf.v = v;
  sf.prev = rt->top;
  rt->top = &sf;
  int r = rt->top->v;
  rt->top = sf.prev;
  return r;
}

// A pointer read out of a va_list is not a stack address.
// CHECK-LABEL: define {{.*}}@set_opaque(
// CHECK-NOT: goc_uptr
// CHECK: ret
void set_opaque(int n, ...) {
  va_list ap;
  va_start(ap, n);
  rt->opaque = va_arg(ap, void *);
  va_end(ap);
}

// *pstack_top is a heap pointer, though pstack_top points at the caller's
// local (js_inner_module_linking).
static void link_mod(struct mod *m, struct mod **pstack_top) {
  m->prev = *pstack_top;
  *pstack_top = m;
}
void link_all(struct mod *a, struct mod *b) {
  struct mod *top = 0;
  link_mod(a, &top);
  link_mod(b, &top);
  rt->stack = top;
}

// A local given to the explicit sptr API stays on the goroutine stack; its
// raw address in a global is still an error.
// ERR: error: sptr escape
// ERR: in function 'explicit_and_raw'
#ifndef OK_ONLY
int64_t explicit_and_raw(void) {
  int64_t x = 7;
  goc_uptr u = goc_uptr_from_sptr(&x);
  gp = &x;
  return *(int64_t *)goc_uptr_as_sptr(u);
}
#endif

// SUM: summary: 0 error(s), scoped dynamic allocas=0, implicit uptr stores=0, decoded pointer loads=0, guarded returns=0, folded re-encodes=0,
// ERR: summary: 1 error(s)

// RUN: %goc-clang-ll -target x86_64-linux-gnu -o %t.ll %s
// RUN: %goc-clang-ll -target x86_64-linux-gnu -DOK_ONLY -o %t.ok.ll %s
// RUN: not %goc-color-escape -default-ptr-color=cptr -goc-shadow-stack %t.ll -o /dev/null 2>&1 | FileCheck --check-prefix=ERR %s
// RUN: %goc-color-escape -default-ptr-color=cptr -goc-shadow-stack %t.ok.ll -o %t.out.ll 2>&1 | FileCheck --check-prefix=SUM %s
// RUN: FileCheck %s < %t.out.ll
