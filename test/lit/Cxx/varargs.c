// goc-cxx, amd64: a variadic argument with 16-byte alignment takes the next
// 8-byte slot in the caller and in va_arg, since a goroutine's stack pointer is
// a multiple of 8 only.
// RUN: %goc-clang-ll --target=x86_64-linux-gnu %s -o - | %opt-goc -passes=goc-cxx -S -o - | FileCheck %s
#include <stdarg.h>

typedef struct {
  long double d;
  int i;
} S;

// CHECK-LABEL: define dso_local x86_fp80 @callee(
// CHECK-NOT: ptrmask
// CHECK: load x86_fp80, ptr %{{[0-9]+}}, align 8
// CHECK-NOT: ptrmask
// CHECK: call void @llvm.memcpy.p0.p0.i64(ptr align 16 %{{[0-9]+}}, ptr align 8 %{{[0-9]+}}, i64 32
long double callee(int n, ...) {
  va_list ap;
  va_start(ap, n);
  long double x = va_arg(ap, long double);
  S s = va_arg(ap, S);
  va_end(ap);
  return x + s.d;
}

// The fixed arguments keep the ABI's places.
// CHECK-LABEL: define dso_local x86_fp80 @caller(
// CHECK: store x86_fp80 0xK40008000000000000000, ptr [[C:%[0-9]+]]
// CHECK: call x86_fp80 (i32, ...) @callee(i32 noundef 1, ptr byval([16 x i8]) align 8 [[C]], ptr noundef byval(%struct.S) align 8 %{{[0-9]+}})
long double caller(S s) { return callee(1, 2.0L, s); }
long double fixed(long double, S s);
// CHECK: call x86_fp80 @fixed(x86_fp80 noundef 0xK3FFF8000000000000000, ptr noundef byval(%struct.S) align 16
long double plain(S s) { return fixed(1.0L, s); }
// CHECK: @llvm.ptrmask
void *own(char *p) { return __builtin_align_up(p, 16); }
