/* gptr: what the color pass does with Go memory (docs/language.md §3.5).
 * A gptr parameter is marked for goc-stackmap ("goc.gptr"); a gptr result
 * is colored; every pointer store, memcpy/memmove and memset into Go memory
 * becomes a call to a no-preempt helper that takes the write barrier
 * through sync/atomic.StorePointer / runtime.memclrHasPointers stubs. A
 * scalar store into Go memory and a copy out of it stay as they are. */
#include "goc.h"
#include <stdint.h>

struct node {
  gptr(struct node) next;
  int64_t val;
  gptr(int64_t) box;
};

struct plain { /* a Go struct described without colors */
  struct node *link;
};

__go_extern("main.newBox") gptr(int64_t) new_box(int64_t v);

void link_nodes(gptr(struct node) a, gptr(struct node) b) {
  a->next = b;
  a->val = 3;
  a->box = new_box(4);
  a->next = 0;
}

void link_plain(gptr(struct plain) p, gptr(struct node) n) { p->link = n; }

void copies(gptr(struct node) a, const struct node *c, gptr(uint8_t) buf) {
  struct node local = *a;
  *a = *c;
  __builtin_memcpy(buf, c, 5);
  __builtin_memset(a, 0, sizeof *a);
  (void)local;
}

/* An uncolored local takes the default color; a Go pointer makes it gptr. */
int64_t plain_local(gptr(struct node) a) {
  struct node *q = a->next;
  return q->val;
}

// RUN: %goc-clang-ll -o %t.ll %s
// RUN: %goc-color-escape -default-ptr-color=cptr %t.ll -o %t.color.ll 2>&1 | FileCheck --check-prefix=SUM %s
// RUN: FileCheck %s < %t.color.ll
// RUN: %goc-color-escape %t.ll -o %t.auto.ll 2>&1 | FileCheck --check-prefix=SUM %s
// SUM: summary: 0 error(s)
// SUM-SAME: go-memory writes=7

// CHECK-DAG: @llvm.global.annotations = {{.*}} ptr @goc_wb_store_[[H:[0-9a-f]+]], ptr @goc.wb.ann
// CHECK-DAG: ptr @goc_wb_clear_[[H]], ptr @goc.wb.ann
// CHECK-DAG: c"goc.attr.go_extern:sync/atomic.StorePointer|v|p|p\00"
// CHECK-DAG: c"goc.attr.go_extern:runtime.memclrHasPointers|v|i64|i64\00"
// CHECK-DAG: @runtime.writeBarrier = external dso_local global i8

// CHECK-LABEL: define {{.*}}void @link_nodes(ptr noundef "goc.gptr" %0, ptr noundef "goc.gptr" %1)
// CHECK: call void @goc.gptr.store(
// CHECK: store i64 3, ptr
// CHECK: call ptr @new_box(i64 noundef 4), !goc.color ![[G:[0-9]+]]
// CHECK: call void @goc.gptr.store(
// CHECK: call void @goc.gptr.store(ptr {{%[0-9]+}}, ptr null)
// CHECK-NOT: store ptr {{.*}}, ptr {{%[0-9]+}}, align 8
// CHECK: ret void

// CHECK-LABEL: define {{.*}}void @link_plain(
// CHECK: call void @goc.gptr.store(

// CHECK-LABEL: define {{.*}}void @copies(
// CHECK: call void @llvm.memcpy.p0.p0.i64(ptr align 8 %{{.*}}, ptr align 8 %{{.*}}, i64 24
// CHECK: call void @goc.gptr.memmove(ptr %{{.*}}, ptr %{{.*}}, i64 24)
// CHECK: call void @goc.gptr.memmove(ptr %{{.*}}, ptr %{{.*}}, i64 5)
// CHECK: call void @goc.gptr.memset(ptr %{{.*}}, i8 0, i64 24)

// CHECK-LABEL: define {{.*}}i64 @plain_local(
// CHECK: alloca ptr, align 8, !goc.color ![[G]]
// CHECK: alloca ptr, align 8, !goc.color ![[G]]

// CHECK-LABEL: define internal void @goc.gptr.store(
// CHECK-SAME: ptr %0, ptr %1) #[[NP:[0-9]+]]
// CHECK: load volatile i8, ptr @runtime.writeBarrier
// CHECK: call void @goc_wb_store_[[H]](
// CHECK: store ptr %1, ptr %0, align 1
// CHECK-LABEL: define internal void @goc.gptr.memmove(
// CHECK: call void @goc_wb_clear_[[H]](
// CHECK: call void @goc_wb_clear_[[H]](
// CHECK-LABEL: define internal void @goc.gptr.memset(
// CHECK: call void @goc_wb_clear_[[H]](
// CHECK: attributes #[[NP]] = { noinline {{.*}}nounwind {{.*}}"goc-nopreempt" "no-builtins"
// CHECK: ![[G]] = !{!"gptr"}
