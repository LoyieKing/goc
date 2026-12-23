// goc-cxx: a thread_local becomes a control record and __goc_tls_get calls.
// RUN: %goc-clang --target=x86_64-unknown-linux-gnu -std=c++20 -fno-exceptions -fno-rtti -emit-llvm -S -O1 -Xclang -disable-llvm-passes %s -o %t.ll
// RUN: %opt-goc -passes=goc-cxx -S %t.ll -o %t.out.ll
// RUN: FileCheck %s < %t.out.ll
// RUN: FileCheck --check-prefix=NOWEAK %s < %t.out.ll

struct D { D(); ~D(); long v; };
thread_local long zero;
thread_local long init = 7;
static thread_local char wide[3] __attribute__((aligned(64)));
thread_local D dynamic;
extern thread_local long elsewhere;
extern "C" __thread int c_style;

// CHECK-NOT: thread_local
// The record: size, alignment, initial image, index.
// CHECK-DAG: @__goc_tlsv_zero = dso_local global { i64, i64, ptr, i64 } { i64 8, i64 8, ptr null, i64 0 }
// CHECK-DAG: @__goc_tlsv_init = dso_local global { i64, i64, ptr, i64 } { i64 8, i64 8, ptr @__goc_tlsv_init.init, i64 0 }
// CHECK-DAG: @__goc_tlsv_init.init = private constant i64 7
// CHECK-DAG: @__goc_tlsv__ZL4wide = internal global { i64, i64, ptr, i64 } { i64 3, i64 64, ptr null, i64 0 }
// CHECK-DAG: @__goc_tlsv_elsewhere = external {{.*}}global { i64, i64, ptr, i64 }
// CHECK-DAG: @__goc_tlsv_c_style = external {{.*}}global { i64, i64, ptr, i64 }

long read() { return zero + init + wide[0] + c_style; }
// CHECK-LABEL: define{{.*}} i64 @_Z4readv
// CHECK: call{{.*}} ptr @__goc_tls_get(ptr @__goc_tlsv_zero)
// CHECK: call{{.*}} align 64 ptr @__goc_tls_get(ptr @__goc_tlsv__ZL4wide)

long other() { return elsewhere; }
// The defining file always has the initialiser of a thread_local, so the
// test for it is of an ordinary symbol.
// NOWEAK-NOT: extern_weak

long made() { return dynamic.v; }

long *pick(int c, long *o) { return c ? &zero : o; }
// CHECK-LABEL: define{{.*}} ptr @_Z4pickiPl
// CHECK: call{{.*}} ptr @__goc_tls_get(ptr @__goc_tlsv_zero)

// The empty initialisers of the variables that have nothing to run, for
// files that only declare them.
// CHECK-DAG: define dso_local void @_ZTH4init()
// CHECK-DAG: define dso_local void @_ZTH4zero()
// CHECK-DAG: define{{.*}} void @_ZTH7dynamic()
