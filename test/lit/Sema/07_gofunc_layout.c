/* The color annotation of a Go func value carries its C layout (the
 * __go_extern descriptor syntax) for the IR pass, on variables, parameters,
 * fields, globals and results, and through a typedef. A gptr data pointer
 * declared through a typedef gets its color too. */
#include "goc.h"

typedef struct { int32_t a, b; } pair;
typedef pair pair_fn(pair, goc_string);
typedef gofunc(pair_fn) pair_go;
typedef gptr(int64_t) gint;

gofunc(pair_fn) g_fn;
struct s { pair_go fn; };
int64_t f1(pair_go f) { return f((pair){1, 2}, (goc_string){0, 0}).a; }
int64_t f2(struct s *x) { return x->fn((pair){1, 2}, (goc_string){0, 0}).b; }
int64_t f3(gint p) { return *p; }

// RUN: %goc-clang-ll -o %t.ll %s
// RUN: FileCheck %s < %t.ll
// CHECK-DAG: c"goc.color.gptr|{8,4:i32@0,i32@4}|{8,4:i32@0,i32@4}|{16,8:p@0,i64@8}\00"
// CHECK-DAG: c"goc.color.gptr\00"
// CHECK-DAG: @llvm.global.annotations = {{.*}}ptr @g_fn
// CHECK-LABEL: define {{.*}} @f1(
// CHECK: call void @llvm.var.annotation
// CHECK-LABEL: define {{.*}} @f2(
// CHECK: call ptr @llvm.ptr.annotation
// CHECK-LABEL: define {{.*}} @f3(
// CHECK: call void @llvm.var.annotation
