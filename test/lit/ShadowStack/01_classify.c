/* Which locals -goc-shadow-stack moves off the goroutine stack
 * (docs/design/shadow-stack.md §4): only those whose address may outlive
 * what the stack copier can see. A function with such locals allocates one
 * shadow frame (goc_shadowalloc, the size of those locals) and releases it
 * at every return; the others are unchanged. */
#include <stdarg.h>
#include <stdint.h>

struct frame { struct frame *prev; int v; };
struct rt { struct frame *top; } *rt;
extern void ext(int *);
extern void ext_va(int, va_list);
int *gp;
extern void ext_u(uintptr_t);

static void helper(int *p) { (*p)++; }
static int *ident(int *p) { return p; }
static void rec_keep(int *p, int n) {
  if (n)
    rec_keep(p, n - 1);
  else
    gp = p;
}
static int rec_read(int *p, int n) { return n ? rec_read(p, n - 1) : *p; }

// CHECK-LABEL: define {{.*}}@safe_array(
// CHECK-NOT: goc_shadowalloc
// CHECK: ret
int safe_array(int n) {
  int a[64];
  for (int i = 0; i < 64; i++)
    a[i] = i * n;
  int *p = &a[3];
  return a[0] + *p;
}

// A static callee that only reads and writes through its formal.
// CHECK-LABEL: define {{.*}}@nocapture_helper(
// CHECK-NOT: goc_shadowalloc
// CHECK: ret
int nocapture_helper(int n) {
  int x = n;
  helper(&x);
  return x;
}

// CHECK-LABEL: define {{.*}}@stored_in_heap(
// CHECK: call ptr @goc_shadowalloc(i64 16,
// CHECK: call void @goc_shadowrelease(
// CHECK-NEXT: ret
int stored_in_heap(void) {
  struct frame sf;
  sf.prev = rt->top;
  rt->top = &sf;
  sf.v = 1;
  rt->top = sf.prev;
  return sf.v;
}

// CHECK-LABEL: define {{.*}}@external_callee(
// CHECK: call ptr @goc_shadowalloc(i64 16,
int external_callee(void) {
  int y = 1;
  ext(&y);
  return y;
}

// ident returns its formal: kept in a global it escapes, read back it does not.
// CHECK-LABEL: define {{.*}}@returned_kept(
// CHECK: call ptr @goc_shadowalloc(i64 16,
void returned_kept(void) {
  int z = 2;
  gp = ident(&z);
}
// CHECK-LABEL: define {{.*}}@returned_read(
// CHECK-NOT: goc_shadowalloc
// CHECK: ret
int returned_read(void) {
  int w = 3;
  int *r = ident(&w);
  return *r;
}

// An address as an integer: comparing it is fine, passing it on is not.
// CHECK-LABEL: define {{.*}}@int_compare(
// CHECK-NOT: goc_shadowalloc
// CHECK: ret
int int_compare(uintptr_t k) {
  int x = 0;
  volatile uintptr_t at = (uintptr_t)&x ^ k;
  return ((uintptr_t)&x ^ k) == at;
}
// CHECK-LABEL: define {{.*}}@int_stored(
// CHECK: call ptr @goc_shadowalloc(i64 16,
void int_stored(void) {
  int x = 0;
  ext_u((uintptr_t)&x);
}

// x reaches a global through two pointer variables: only x moves (16 bytes),
// not p or pp.
// CHECK-LABEL: define {{.*}}@through_slots(
// CHECK: call ptr @goc_shadowalloc(i64 16,
void through_slots(void) {
  int x = 0;
  int *p = &x;
  int **pp = &p;
  gp = *pp;
}

// Recursive callees: one keeps its formal, the other only reads it.
// CHECK-LABEL: define {{.*}}@recursive_keep(
// CHECK: call ptr @goc_shadowalloc(i64 16,
void recursive_keep(void) {
  int x = 0;
  rec_keep(&x, 3);
}
// CHECK-LABEL: define {{.*}}@recursive_read(
// CHECK-NOT: goc_shadowalloc
// CHECK: ret
int recursive_read(void) {
  int x = 5;
  return rec_read(&x, 3);
}

// CHECK-LABEL: define {{.*}}@indirect(
// CHECK: call ptr @goc_shadowalloc(i64 16,
int indirect(void (*f)(int *)) {
  int x = 0;
  f(&x);
  return x;
}

// A va_list points at this frame's own argument area: it stays (the one
// "pinned escaping" local of the summary).
// CHECK-LABEL: define {{.*}}@valist(
// CHECK-NOT: goc_shadowalloc
// CHECK: ret
void valist(int n, ...) {
  va_list ap;
  va_start(ap, n);
  ext_va(n, ap);
  va_end(ap);
}

// 64-byte alignment: 64 + 64 - 16 bytes, then rounded up.
// CHECK-LABEL: define {{.*}}@overaligned(
// CHECK: %[[RAW:.*]] = call ptr @goc_shadowalloc(i64 112,
// CHECK: and i64 {{.*}}, 63
void overaligned(void) {
  _Alignas(64) int buf[16];
  ext(buf);
}

// RUN: %goc-clang-ll -target x86_64-linux-gnu -ffreestanding -o %t.ll %s
// RUN: %goc-color-escape -default-ptr-color=cptr -goc-shadow-stack %t.ll -o %t.out.ll 2>&1 | FileCheck --check-prefix=SUM %s
// SUM: summary: 0 error(s)
// SUM-SAME: shadow locals=8 in 8 function(s), pinned escaping=1
// RUN: FileCheck %s < %t.out.ll
// Off by default: nothing moves.
// RUN: %goc-color-escape -default-ptr-color=cptr %t.ll -o %t.off.ll
// RUN: FileCheck --check-prefix=OFF %s < %t.off.ll
// OFF-NOT: goc_shadowalloc
