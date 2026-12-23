/* A small struct travels as [2 x i64], i128 or { ptr, i64 } and is copied
 * between locals with memcpy. An address in it is followed like a pointer
 * (docs/design/shadow-stack.md §4). */
// RUN: %goc-clang-ll --target=aarch64-unknown-linux-gnu %s -o %t.a64.ll
// RUN: %goc-color-escape %t.a64.ll -o - | FileCheck %s
// RUN: %goc-clang-ll --target=x86_64-unknown-linux-gnu %s -o %t.x86.ll
// RUN: %goc-color-escape %t.x86.ll -o - | FileCheck %s

struct span { long *p; long n; };
struct big { long *p; long v[4]; };
struct cursor { struct span at; long *q; } *heap;

static void keep(struct span s) { heap->at = s; }
static struct span tail(struct span s) { struct span r = s; r.p++; return r; }
static long sum(struct span s) { return s.p[0] + s.p[1]; }
static long *of_big(struct big b) { return b.p; }

// CHECK-LABEL: define {{.*}}@captured_by_value(
// CHECK: goc_shadowalloc(
long captured_by_value(void) {
  long v[2] = {1, 2};
  struct span s = {v, 2};
  keep(s);
  return v[0];
}
// CHECK-LABEL: define {{.*}}@returned_in_a_struct(
// CHECK: goc_shadowalloc(
long returned_in_a_struct(void) {
  long v[2] = {1, 2};
  struct span s = {v, 2};
  heap->at = tail(s);
  return v[0];
}
// CHECK-LABEL: define {{.*}}@read_from_a_copy(
// CHECK: goc_shadowalloc(
long read_from_a_copy(void) {
  long v = 1;
  struct big b = {&v};
  heap->q = of_big(b);
  return v;
}
// CHECK-LABEL: define {{.*}}@only_read(
// CHECK-NOT: goc_shadowalloc(
// CHECK: ret i64
long only_read(void) {
  long v[2] = {1, 2};
  struct span s = {v, 2};
  return sum(s) + sum(tail(s));
}
