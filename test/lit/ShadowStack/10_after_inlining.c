/* The frame is made after On (docs/design/shadow-stack.md §5): a local whose
 * address escapes only to a callee the inliner then eats is a register again,
 * and the locals of the callees inlined into a function share its one frame.
 * The classification runs on the -O0 IR either way, so the local is marked
 * (!goc.shadow) before On. */

static void add(long *carry, long x) { *carry += x; }
extern void ext(long *);
extern int cond(void);

// goc-color-escape marks it: the address goes to a callee.
// MARK-LABEL: define {{.*}}@inlined_away(
// MARK: alloca i64{{.*}}!goc.shadow
// After On and goc-shadow-frames: no frame, no local at all.
// CHECK-LABEL: define {{.*}}@inlined_away(
// CHECK-NOT: alloca
// CHECK-NOT: goc_shadowalloc
// CHECK: ret i64
long inlined_away(long a, long b) {
  long carry = a;
  add(&carry, b);
  add(&carry, 1);
  return carry;
}

// Really escapes: one frame, and only one although two inlined calls put
// their locals in it.
static long keep(long x) {
  long slot = x;
  ext(&slot);
  return slot;
}

// CHECK-LABEL: define {{.*}}@two_callees(
// CHECK: call ptr @goc_shadowalloc(i64 16,
// CHECK-NOT: call ptr @goc_shadowalloc(
// CHECK: ret i64
long two_callees(long a) { return keep(a) + keep(a + 1); }

// As goc build at -O>0: clang optimizes, its own passes do not run.
// RUN: %goc-clang -target x86_64-linux-gnu -ffreestanding -emit-llvm -S -O2 \
// RUN:   -fwrapv -fno-strict-aliasing -Xclang -disable-llvm-passes -o %t.ll %s
// RUN: %opt-goc -passes=goc-color-escape -default-ptr-color=cptr -S %t.ll -o %t.mark.ll
// RUN: FileCheck --check-prefix=MARK %s < %t.mark.ll
// RUN: %opt-goc -passes='default<O2>,goc-shadow-frames' -S %t.mark.ll -o %t.out.ll
// RUN: FileCheck %s < %t.out.ll
