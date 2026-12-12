/* A Go func value (gofunc(F), a gptr function pointer) takes and returns
 * what __go_extern does: scalars, pointers and structs of them
 * (goc_string, goc_slice, goc_iface included). Not unions, bit-fields or
 * variadic functions. Its annotation carries the C layout, also through a
 * typedef. */
#include "goc.h"

typedef struct { int a, b; } pair;
typedef union { int i; float f; } u;
typedef struct { int a : 3; } bits;
typedef int64_t ok_fn(int64_t, double, bool, void *, float, uint8_t);
typedef pair ok_struct(pair, goc_string, goc_slice, goc_iface);
typedef void ok_void(void);
typedef u bad_ret(int64_t);
typedef int64_t bad_arg(int64_t, bits);
typedef int64_t bad_var(int, ...);
typedef gofunc(ok_struct) ok_alias;

gofunc(ok_fn) good;
gofunc(ok_struct) good2;
gofunc(ok_void) good3;
ok_alias good4;
u (*plain_c)(int64_t); /* a C function pointer: no restriction */
gofunc(bad_ret) r1;
int64_t use(gofunc(bad_arg) f);
struct holder {
  gofunc(bad_var) v;
};
typedef gofunc(bad_arg) bad_alias;
__go_extern("main.get") gofunc(bad_ret) get_bad(void);

// RUN: not %goc-clang-ll -o %t.ll %s 2>&1 | FileCheck %s
// CHECK-NOT: good
// CHECK-NOT: plain_c
// CHECK: :24:{{[0-9]+}}: error: goc: a Go func value (gptr function pointer) returns u, which has no Go counterpart
// CHECK: :25:{{[0-9]+}}: error: goc: a Go func value (gptr function pointer) takes bits as parameter 2, which has no Go counterpart
// CHECK: :27:{{[0-9]+}}: error: goc: a Go func value (gptr function pointer) cannot be variadic
// CHECK: :29:{{[0-9]+}}: error: goc: a Go func value (gptr function pointer) takes bits as parameter 2
// CHECK: :30:{{[0-9]+}}: error: goc: a Go func value (gptr function pointer) returns u
// CHECK: 5 errors generated.
