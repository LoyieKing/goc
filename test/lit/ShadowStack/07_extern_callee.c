/* A pointer handed to another translation unit (docs/design/shadow-stack.md
 * §4.3): the callee may keep it in memory while it runs, where no stack copy
 * rebases it, so nocapture (which LLVM infers from the name) is not enough. */
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

int vsnprintf(char *, size_t, const char *, va_list);
size_t strlen(const char *);
double frexp(double, int *);
typedef struct { int64_t v[8]; } big;
extern void ext(int64_t *);

// The buffer moves; the va_list (on arm64 the copy passed to vsnprintf)
// stays.
// CHECK-LABEL: define {{.*}}@format(
// CHECK: call ptr @goc_shadowalloc(i64 64,
// CHECK: call void @goc_shadowrelease(
int format(const char *fmt, ...) {
  char buf[64];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  return n + buf[0];
}

// CHECK-LABEL: define {{.*}}@reads_only(
// CHECK-NOT: goc_shadowalloc
// CHECK: ret
double reads_only(double d) {
  char s[8] = "abc";
  int e;
  d = frexp(d, &e);
  return d + e + (double)strlen(s);
}

// b is built in the caller's result buffer, whose address must not leave.
// CHECK-LABEL: define {{.*}}@result_escapes(
// CHECK: [[S:%.*]] = call ptr @goc_shadowalloc(i64 64,
// CHECK: call void @ext(
// CHECK: call void @llvm.memcpy{{.*}}(ptr align 8 %0, ptr align 8 %{{.*}}, i64 64,
// CHECK: call void @goc_shadowrelease(
// CHECK-NEXT: ret void
big result_escapes(void) {
  big b;
  ext(b.v);
  return b;
}

// CHECK-LABEL: define {{.*}}@result_plain(
// CHECK-NOT: goc_shadowalloc
// CHECK: ret void
big result_plain(int64_t n) {
  big b;
  for (int i = 0; i < 8; i++)
    b.v[i] = n;
  return b;
}

// RUN: %goc-clang-ll -target aarch64-linux-gnu -ffreestanding -o %t.ll %s
// RUN: %goc-color-escape -default-ptr-color=cptr %t.ll -o %t.out.ll
// RUN: FileCheck %s < %t.out.ll
// RUN: %goc-clang-ll -target x86_64-linux-gnu -ffreestanding -o %t.x.ll %s
// RUN: %goc-color-escape -default-ptr-color=cptr %t.x.ll -o %t.x.out.ll
// RUN: FileCheck %s < %t.x.out.ll
