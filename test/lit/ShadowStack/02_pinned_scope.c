/* Locals that stay on the Go stack although their address escapes
 * (docs/design/shadow-stack.md §4.4), and the scope a shadow frame uses
 * (§5): with the pool for VLAs too it joins the function's dynamic-alloca
 * scope; otherwise it takes its own. */
#include "goc.h"
#include "goc_uptr.h"
#include <stdint.h>

extern void ext(void *);
extern void take_slice(goc_slice s);

struct gholder { gptr(int64_t) p; int64_t n; };

// A struct with a Go pointer field: pinned, even though ext may keep it.
// CHECK-LABEL: define {{.*}}@go_pointer_field(
// CHECK-NOT: goc_shadowalloc
// CHECK: ret
void go_pointer_field(gptr(int64_t) p) {
  struct gholder h;
  h.p = p;
  h.n = 1;
  ext(&h);
}

// The explicit sptr API names the goroutine stack: the local stays there.
// CHECK-LABEL: define {{.*}}@explicit_api(
// CHECK-NOT: goc_shadowalloc
// CHECK: ret
int64_t explicit_api(void) {
  int64_t x = 7;
  goc_uptr u = goc_uptr_from_sptr(&x);
  return *(int64_t *)goc_uptr_as_sptr(u);
}

// A VLA and an escaping local in one function.
// POOL-LABEL: define {{.*}}@with_vla(
// POOL: %[[HEAD:[^ ]+]] = alloca ptr, align 8{{.*}}!goc.dynscope
// POOL-NOT: !goc.dynscope
// POOL: call ptr @goc_shadowalloc(i64 16, ptr %[[HEAD]])
// POOL-NOT: goc_shadowrelease
// POOL: call void @goc_dynrelease(ptr %[[HEAD]])
// POOL-NEXT: ret
// HEAP-LABEL: define {{.*}}@with_vla(
// HEAP: %[[SH:goc.shadow.head]] = alloca ptr, align 8{{.*}}!goc.dynscope
// HEAP: call ptr @goc_shadowalloc(i64 16, ptr %[[SH]])
// HEAP: call void @goc_dynrelease(
// HEAP-NEXT: call void @goc_shadowrelease(ptr %[[SH]])
// HEAP-NEXT: ret
int64_t with_vla(int n) {
  int64_t v[n];
  int64_t x = 0;
  ext(&x);
  for (int i = 0; i < n; i++)
    v[i] = i;
  return v[n - 1] + x;
}

// RUN: %goc-clang-ll -o %t.ll %s
// RUN: %goc-color-escape -default-ptr-color=cptr -goc-shadow-stack %t.ll -o %t.heap.ll
// RUN: FileCheck %s < %t.heap.ll
// RUN: FileCheck --check-prefix=HEAP %s < %t.heap.ll
// RUN: %goc-color-escape -default-ptr-color=cptr -goc-shadow-stack -goc-fast-stack-alloca %t.ll -o %t.pool.ll
// RUN: FileCheck --check-prefix=POOL %s < %t.pool.ll
