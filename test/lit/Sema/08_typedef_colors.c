/* A typedef name with a color means the same as the color macro written at
 * the declaration: variables, parameters, fields, globals and results
 * declared through it are annotated with that color, through typedef chains
 * and qualifiers. */
#include "goc.h"

typedef cptr(int) cint;
typedef sptr(int) sint;
typedef uptr(int) uint_u;
typedef auto_ptr(int) aint;
typedef cint cint2;           /* a chain keeps the color */

cint2 g_c;
struct box { uint_u u; const cint c; };
cint f_ret(sint p) { return (cint)(p != 0); }
#ifdef BAD
sint bad(sint p) { return p; }  /* the typedef'd result is an sptr */
#endif
int f_auto(void) { int x = 1; aint a = &x; return *a; }
int f_param(goc_uptr u, struct box *b) { return u != 0 && b->u != 0; }

// RUN: %goc-clang-ll -o %t.ll %s
// RUN: FileCheck %s < %t.ll
// RUN: not %goc-clang-ll -DBAD -o %t.bad.ll %s 2>&1 | FileCheck --check-prefix=BAD %s
// BAD: error: goc: sptr escape
// CHECK-DAG: c"goc.color.cptr\00"
// CHECK-DAG: c"goc.color.sptr\00"
// CHECK-DAG: c"goc.color.uptr\00"
// CHECK-DAG: c"goc.color.auto\00"
// CHECK-DAG: @llvm.global.annotations = {{.*}}ptr @g_c{{.*}}ptr @f_ret
// CHECK-LABEL: define {{.*}} @f_ret(
// CHECK: call void @llvm.var.annotation
// CHECK-LABEL: define {{.*}} @f_auto(
// CHECK: call void @llvm.var.annotation
// CHECK-LABEL: define {{.*}} @f_param(
// CHECK: call void @llvm.var.annotation
// CHECK: call ptr @llvm.ptr.annotation
