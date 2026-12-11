/* gofunc: a call through a Go func value becomes a call of a per-signature
 * stub declared __go_extern("goc.funcval") with the value first. Only
 * storage declared gofunc / gptr (variable, parameter, field, global, a
 * declared result) counts: a C function pointer read out of Go memory, or
 * an ordinary C function pointer, is still called directly. */
#include "goc.h"
#include <stdint.h>

typedef int64_t binop(int64_t, int64_t);
typedef bool pred(int8_t);

struct ops {
  binop *cfn;          /* a C function, though the struct is in Go memory */
  gofunc(binop) gfn;
};

gofunc(binop) g_fn;
__go_extern("main.makeAdder") gofunc(binop) make_adder(int64_t k);
int64_t c_add(int64_t a, int64_t b) { return a + b; }

int64_t param(gofunc(binop) f) { return f(1, 2); }
int64_t fields(gptr(struct ops) o) { return o->cfn(3, 4) + o->gfn(5, 6); }
int64_t global(void) { return g_fn(7, 8); }
int64_t result(void) { return make_adder(1)(9, 10); }
int64_t uncolored(gptr(struct ops) o) {
  binop *f = o->gfn; /* every store is a Go func value */
  return f(11, 12);
}
int64_t c_only(binop *f) {
  binop *g = c_add;
  return f(13, 14) + g(15, 16);
}
bool small(gofunc(pred) p) { return p(-1); }
int64_t pass_on(gofunc(binop) f) { return param(f); }

// RUN: %goc-clang-ll -o %t.ll %s
// RUN: %goc-color-escape -default-ptr-color=cptr %t.ll -o %t.color.ll 2>&1 | FileCheck --check-prefix=SUM %s
// RUN: FileCheck %s < %t.color.ll
// SUM: 0 error(s)
// SUM-SAME: go func calls=6

// CHECK-DAG: c"goc.attr.go_extern:goc.funcval|i64|p|i64|i64\00"
// CHECK-DAG: c"goc.attr.go_extern:goc.funcval|i1|p|i8\00"

// CHECK-LABEL: define {{.*}}i64 @param(
// CHECK: call i64 @goc_gofunc_[[B:[0-9a-f]+_[0-9a-f]+]](ptr %{{[0-9]+}}, i64 noundef 1, i64 noundef 2)
// CHECK-LABEL: define {{.*}}i64 @fields(
// CHECK: call i64 %{{[0-9]+}}(i64 noundef 3, i64 noundef 4)
// CHECK: call i64 @goc_gofunc_[[B]](ptr %{{[0-9]+}}, i64 noundef 5, i64 noundef 6)
// CHECK-LABEL: define {{.*}}i64 @global(
// CHECK: call i64 @goc_gofunc_[[B]](ptr %{{[0-9]+}}, i64 noundef 7, i64 noundef 8)
// CHECK-LABEL: define {{.*}}i64 @result(
// CHECK: call i64 @goc_gofunc_[[B]](ptr %{{[0-9]+}}, i64 noundef 9, i64 noundef 10)
// CHECK-LABEL: define {{.*}}i64 @uncolored(
// CHECK: call i64 @goc_gofunc_[[B]](ptr %{{[0-9]+}}, i64 noundef 11, i64 noundef 12)
// CHECK-LABEL: define {{.*}}i64 @c_only(
// CHECK: call i64 %{{[0-9]+}}(i64 noundef 13, i64 noundef 14)
// CHECK: call i64 %{{[0-9]+}}(i64 noundef 15, i64 noundef 16)
// CHECK-LABEL: define {{.*}} @small(
// CHECK: call {{.*}}zeroext i1 @goc_gofunc_{{[0-9a-f]+_[0-9a-f]+}}(ptr %{{[0-9]+}}, i8 noundef signext -1)
// CHECK: declare dso_local i64 @goc_gofunc_[[B]](ptr, i64 noundef, i64 noundef)
