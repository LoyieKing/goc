/* A Go func value (gofunc(F), a gptr function pointer) takes and returns
 * only scalars and pointers, and is not variadic: its call stub is planned
 * from the IR signature, where a small struct is already coerced. */
#include "goc.h"

typedef struct { int a, b; } pair;
typedef int64_t ok_fn(int64_t, double, bool, void *, float, uint8_t);
typedef void ok_void(void);
typedef pair bad_ret(int64_t);
typedef int64_t bad_arg(int64_t, pair);
typedef int64_t bad_var(int, ...);

gofunc(ok_fn) good;
gofunc(ok_void) good2;
pair (*plain_c)(int64_t); /* a C function pointer: no restriction */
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
// CHECK: :16:{{[0-9]+}}: error: goc: a Go func value (gptr function pointer) returns pair; only scalars and pointers cross
// CHECK: :17:{{[0-9]+}}: error: goc: a Go func value (gptr function pointer) takes pair as parameter 2; only scalars and pointers cross
// CHECK: :19:{{[0-9]+}}: error: goc: a Go func value (gptr function pointer) cannot be variadic
// CHECK: :21:{{[0-9]+}}: error: goc: a Go func value (gptr function pointer) takes pair as parameter 2
// CHECK: :22:{{[0-9]+}}: error: goc: a Go func value (gptr function pointer) returns pair
// CHECK: 5 errors generated.
