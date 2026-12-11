/* FAIL: a function pointer that is a Go func value on some paths and a C
 * function on others, and a Go func value handed to a C function of this
 * TU whose parameter is not gofunc (it would run the funcval as code). */
#include "goc.h"
#include <stdint.h>

typedef int64_t binop(int64_t, int64_t);
int64_t c_add(int64_t a, int64_t b) { return a + b; }
int64_t take_c(binop *f) { return f(1, 2); }
int64_t take_go(gofunc(binop) f) { return f(1, 2); }

int64_t mixed(gofunc(binop) g, int c) {
  binop *f = c_add;
  if (c)
    f = g;
  return f(1, 2);
}
int64_t pass_to_c(gofunc(binop) g) { return take_c(g); }
int64_t ok(gofunc(binop) g) { return take_go(g); }

// RUN: %goc-clang-ll -o %t.ll %s
// RUN: not %goc-color-escape -default-ptr-color=cptr %t.ll -o %t.color.ll 2>&1 | FileCheck %s
// CHECK-DAG: error: this function pointer holds a Go func value on some paths and a C function on others
// CHECK-DAG: in function 'mixed'
// CHECK-DAG: error: passes a Go func value as parameter 1 of take_c, which is not declared gofunc(F)
// CHECK-DAG: in function 'pass_to_c'
// CHECK-NOT: in function 'ok'
// CHECK: summary: 2 error(s)
