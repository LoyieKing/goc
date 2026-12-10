/* A __go_extern annotation carries the C layout of the result and each
 * parameter (clang/sema/SemaGocColors.cpp): the IR only keeps how C passes
 * them (byval, an AAPCS64 indirect pointer, coerced integers). */
#include "goc.h"

typedef struct {
  int32_t a, b;
  double d[3];
  bool f;
} big_t;
typedef union {
  int i;
  float f;
} un_t;

__go_extern("main.F") goc_slice f(goc_string s, big_t b, char c, float x, double *p);
__go_extern("main.F") goc_slice f(goc_string s, big_t b, char c, float x, double *p);
__go_extern("main.G") void g(un_t u, goc_iface i);

int64_t use(void) {
  goc_string s = {"x", 1};
  big_t b;
  un_t u;
  goc_iface i = {0, 0};
  b.a = 0;
  u.i = 0;
  g(u, i);
  return f(s, b, 1, 2.0f, 0).len;
}

// RUN: %goc-clang-ll -o %t.ll %s
// RUN: FileCheck %s < %t.ll
// The redeclaration does not append a second descriptor (the string would
// not match).
// CHECK-DAG: c"goc.attr.go_extern:main.F|{24,8:p@0,i64@8,i64@16}|{16,8:p@0,i64@8}|{40,8,!:i32@0,i32@4,f64@8,f64@16,f64@24,i1@32}|i8|f32|p\00"
// A union has no Go counterpart.
// CHECK-DAG: c"goc.attr.go_extern:main.G|v|?|{16,8:p@0,p@8}\00"
