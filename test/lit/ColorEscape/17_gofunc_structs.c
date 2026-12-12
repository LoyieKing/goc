/* gofunc with structs: the stub's descriptor is the C layout Sema wrote
 * after the color (the IR has coerced or split the structs), and with an
 * sret result the func value comes right after the sret pointer. Through a
 * typedef too. */
#include "goc.h"
#include <stdint.h>

typedef struct { int64_t a, b, c; } big;
typedef struct { int32_t a, b; } pair;
typedef big big_fn(big, int64_t);
typedef pair pair_fn(pair, goc_string);
typedef gofunc(pair_fn) pair_go;

int64_t use_big(gofunc(big_fn) f) {
  big b = {1, 2, 3};
  return f(b, 4).c;
}
int64_t use_pair(pair_go f) {
  goc_string s = {"x", 1};
  return f((pair){1, 2}, s).b;
}

// RUN: %goc-clang-ll -o %t.ll %s
// RUN: %goc-color-escape -default-ptr-color=cptr %t.ll -o %t.color.ll 2>&1 | FileCheck --check-prefix=SUM %s
// RUN: FileCheck %s < %t.color.ll
// SUM: 0 error(s)
// SUM-SAME: go func calls=2
// CHECK-DAG: c"goc.attr.go_extern:goc.funcval|{24,8:i64@0,i64@8,i64@16}|p|{24,8:i64@0,i64@8,i64@16}|i64\00"
// CHECK-DAG: c"goc.attr.go_extern:goc.funcval|{8,4:i32@0,i32@4}|p|{8,4:i32@0,i32@4}|{16,8:p@0,i64@8}\00"
// CHECK-LABEL: define {{.*}} @use_big(
// CHECK: call void @goc_gofunc_{{[0-9a-f]+_[0-9a-f]+}}(ptr {{.*}}sret({{.*}}) {{.*}}%{{[0-9]+}}, ptr %{{[0-9]+}},
// CHECK-LABEL: define {{.*}} @use_pair(
// CHECK: call {{.*}} @goc_gofunc_{{[0-9a-f]+_[0-9a-f]+}}(ptr %{{[0-9]+}},
