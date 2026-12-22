/* A function with a struct in its signature carries the C layout of its
 * result and parameters, goc.abi|... (clang/sema/SemaGocColors.cpp): the
 * Go -> C thunk cannot tell { float, int } from the i64 clang makes of it. */
#include "goc.h"

typedef struct {
  float x;
  int32_t y;
} pt;
typedef union {
  int64_t i;
  double d;
} un;
struct late;

pt ab_def(pt p, int8_t c) { return p; }
int64_t ab_union(un u) { return u.i; }
int64_t ab_scalar(int64_t a, double *p) { return a; }
static __attribute__((noinline)) pt ab_static(pt p) { return p; }
pt ab_extern(pt *p, pt q);
void ab_late(struct late l);
struct late {
  char *s;
  int32_t n[2];
};
void ab_late(struct late l);

pt ab_use(pt p) {
  struct late l = {0, {1, 2}};
  ab_late(l);
  return ab_static(ab_extern(&p, p));
}

// RUN: %goc-clang-ll -o %t.ll %s
// RUN: FileCheck %s < %t.ll
// RUN: not grep "goc.abi|i64|i64|p" %t.ll
// CHECK-DAG: c"goc.abi|{8,4:f32@0,i32@4}|{8,4:f32@0,i32@4}|i8\00"
// CHECK-DAG: c"goc.abi|i64|?\00"
// CHECK-DAG: c"goc.abi|{8,4:f32@0,i32@4}|p|{8,4:f32@0,i32@4}\00"
// The redeclaration after the struct is complete replaces the annotation.
// CHECK-DAG: c"goc.abi|v|{16,8,!:p@0,i32@8,i32@12}\00"
// CHECK: @llvm.global.annotations =
// CHECK-NOT: @ab_static
// CHECK-NOT: @ab_scalar
// CHECK: section "llvm.metadata"
