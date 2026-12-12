/* An unannotated local's address may be stored in a cptr field (the local
 * moves to the shadow stack); an explicit sptr value may not. */
#include "goc.h"

struct Node {
  cptr(int) field;
};

struct Node g_node;

void store_moved_local(void) {
  int local = 1;
  int *p = &local;
  g_node.field = p; /* local lives in a shadow frame */
  *g_node.field = 2;
  g_node.field = 0;
}

void store_stack_pointer(void) {
  int local = 1;
  sptr(int) p = &local;
  g_node.field = p; /* error: declared goroutine-stack pointer */
}

// RUN: %goc-clang-ll -o %t.ll %s
// RUN: not %goc-color-escape %t.ll -o %t.color.ll 2>&1 | FileCheck %s
// CHECK-NOT: store_moved_local
// CHECK: error: sptr escape: a goroutine stack address cannot be kept in heap or global memory
// CHECK: summary: 1 error(s)
