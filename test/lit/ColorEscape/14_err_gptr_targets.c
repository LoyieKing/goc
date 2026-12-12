/* FAIL: Go memory holds only Go pointers, C pointers or NULL. A stack
 * pointer would not be adjusted when the stack moves; a uptr is not a
 * pointer at all; an atomic update cannot take the barrier. */
#include "goc.h"
#include <stdint.h>

struct node {
  gptr(struct node) next;
  void *any;
};

/* x moves to the shadow stack, so this is no longer a goroutine-stack
 * address in Go memory (a lifetime bug, but not a color error). */
void shadow_into_go(gptr(struct node) n) {
  int64_t x = 1;
  n->any = &x;
}

void uptr_into_go(gptr(struct node) n, sptr(int64_t) s) {
  n->any = goc_uptr_from_sptr((goc_sptr)s);
}

void atomic_into_go(gptr(struct node) n, gptr(struct node) m) {
  __atomic_store_n(&n->next, m, __ATOMIC_SEQ_CST);
}

void ok(gptr(struct node) n, cptr(int64_t) c) {
  n->any = c;
  n->any = 0;
}

// RUN: %goc-clang-ll -o %t.ll %s
// RUN: not %goc-color-escape -default-ptr-color=cptr %t.ll -o %t.color.ll 2>&1 | FileCheck %s
// CHECK-DAG: error: a uptr cannot be stored into Go memory (a gptr target)
// CHECK-DAG: in function 'uptr_into_go'
// CHECK-DAG: error: an atomic pointer update of Go memory (a gptr target) is not supported
// CHECK-DAG: in function 'atomic_into_go'
// CHECK-NOT: in function 'ok'
// CHECK-NOT: in function 'shadow_into_go'
// CHECK: summary: 2 error(s)
