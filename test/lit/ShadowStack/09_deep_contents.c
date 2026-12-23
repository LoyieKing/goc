/* An address several loads away from the argument it came in: x's address is
 * in p, p's address in c, and the callee reads c back from its -O0 spill slot
 * before it follows c->pp to x. A leak that deep makes x dangerous too
 * (docs/design/shadow-stack.md §4.2). libc++'s std::format passes its
 * arguments like this. */
// RUN: %goc-clang-ll --target=aarch64-unknown-linux-gnu %s -o %t.a64.ll
// RUN: %goc-color-escape %t.a64.ll -o - | FileCheck %s
// RUN: %goc-clang-ll --target=x86_64-unknown-linux-gnu %s -o %t.x86.ll
// RUN: %goc-color-escape %t.x86.ll -o - | FileCheck %s

struct cap { long **pp; };
long *kept;

static void keep(long **pp) { kept = *pp; }
static void through(struct cap *c) { keep(c->pp); }
// An int: a long read back and returned could be an address.
struct icap { int **pp; };
static int look(int **pp) { return **pp; }
static int only_through(struct icap *c) { return look(c->pp); }

// CHECK-LABEL: define {{.*}}@three_loads_away(
// CHECK: goc_shadowalloc(
long three_loads_away(void) {
  long x = 1;
  long *p = &x;
  struct cap c = {&p};
  through(&c);
  return x;
}
// CHECK-LABEL: define {{.*}}@only_read_three_loads_away(
// CHECK-NOT: goc_shadowalloc(
// CHECK: ret i32
int only_read_three_loads_away(void) {
  int x = 1;
  int *p = &x;
  struct icap c = {&p};
  return only_through(&c);
}
