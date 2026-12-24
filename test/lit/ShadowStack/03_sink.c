/* Where a shadow frame is allocated (docs/design/shadow-stack.md §5): in the
 * nearest block that dominates every use of its locals, or in several blocks
 * that do together and are reached less often, so a call that never needs them
 * pushes nothing. That block may run more than once per call: the
 * frame is allocated while its scope holds no mark, and found again right
 * after the mark's header after that. With VLAs on the same pool scope the
 * frame stays at entry. */
typedef long long int64_t;

extern void ext(void *);
extern int cond(void);

struct big { int64_t v[8]; };

// The local is only needed on the rare path.
// CHECK-LABEL: define {{.*}}@rare_path(
// CHECK-NOT: goc_shadowalloc
// CHECK: br i1
// CHECK: call ptr @goc_shadowalloc(i64 16,
// CHECK: call void @ext(
// CHECK: call void @goc_shadowrelease(
// CHECK-NEXT: ret
int rare_path(int k) {
  if (k > 100) {
    int x = k;
    ext(&x);
    return x;
  }
  return k + 1;
}

// Used inside a loop: allocated in it, the first time round.
// CHECK-LABEL: define {{.*}}@in_loop(
// CHECK: br label %[[HEAD:[0-9]+]]
// CHECK: [[HEAD]]:
// CHECK: br i1
// CHECK: %goc.shadow.mark = load ptr, ptr %goc.shadow.head
// CHECK-NEXT: %[[FRESH:[0-9]+]] = icmp eq ptr %goc.shadow.mark, null
// CHECK-NEXT: %[[AGAIN:[0-9]+]] = getelementptr inbounds i8, ptr %goc.shadow.mark, i64 32
// CHECK-NEXT: br i1 %[[FRESH]], label %[[NEW:[0-9]+]], label %[[JOIN:[0-9]+]]
// CHECK: [[NEW]]:
// CHECK-NEXT: %goc.shadow = call ptr @goc_shadowalloc(i64 16,
// CHECK: [[JOIN]]:
// CHECK-NEXT: %goc.shadow.base = phi ptr [ %goc.shadow, %[[NEW]] ], [ %[[AGAIN]], %{{[0-9]+}} ]
// CHECK: call void @ext(
// CHECK: br label %[[HEAD]]
// CHECK-NOT: goc_shadowalloc
// CHECK: ret
int in_loop(int n) {
  int s = 0;
  if (n > 0) {
    for (int i = 0; i < n; i++) {
      int x = i;
      ext(&x);
      s += x;
    }
  }
  return s;
}

// Every use is in b, which lies on a cycle that is not a natural loop (it
// has two entries, a and b): the frame is allocated in b like in a loop.
// CHECK-LABEL: define {{.*}}@irreducible(
// CHECK: and i32 {{.*}}, 1
// CHECK: br i1
// CHECK: %goc.shadow.mark = load ptr, ptr %goc.shadow.head
// CHECK: call ptr @goc_shadowalloc(i64 16,
// CHECK: %goc.shadow.base = phi ptr
// CHECK: call void @ext(
// CHECK-NOT: goc_shadowalloc
// CHECK: ret
int irreducible(int k) {
  if (k > 5) {
    if (k & 1)
      goto b;
  a:
    k++;
  b:;
    int x = k;
    ext(&x);
    if (cond())
      goto a;
    return x;
  }
  return 0;
}

// A byval formal: the copy moves with the frame, and is made once, where the
// frame is allocated.
// CHECK-LABEL: define {{.*}}@byval_rare(
// CHECK: br i1
// CHECK: call ptr @goc_shadowalloc(i64 64,
// CHECK-NEXT: getelementptr
// CHECK-NEXT: call void @llvm.memcpy
// CHECK: %goc.shadow.base = phi ptr
// CHECK-NOT: call void @llvm.memcpy
// CHECK: ret
int64_t byval_rare(struct big b, int k) {
  if (k) {
    ext(&b);
    return b.v[0];
  }
  return k;
}

// CHECK-LABEL: define {{.*}}@byval_loop(
// CHECK: call ptr @goc_shadowalloc(i64 64,
// CHECK-NEXT: getelementptr
// CHECK-NEXT: call void @llvm.memcpy
// CHECK: %goc.shadow.base = phi ptr
// CHECK-NOT: call void @llvm.memcpy
// CHECK: ret
void byval_loop(struct big b, int n) {
  for (int i = 0; i < n; i++)
    ext(&b);
}

// Locals of different rare cases: the only block above both is the entry, so
// each case allocates the frame. The slots of a case come from its own.
// CHECK-LABEL: define {{.*}}@two_cases(
// CHECK-NOT: goc_shadowalloc
// CHECK: br i1
// CHECK: call ptr @goc_shadowalloc(i64 80,
// CHECK: %[[B1:goc.shadow.base[0-9]*]] = phi ptr
// CHECK: = getelementptr inbounds i8, ptr %[[B1]], i64
// CHECK: call void @ext(
// CHECK: call ptr @goc_shadowalloc(i64 80,
// CHECK: %[[B2:goc.shadow.base[0-9]*]] = phi ptr
// CHECK: = getelementptr inbounds i8, ptr %[[B2]], i64
// CHECK: call void @ext(
// CHECK-NOT: goc_shadowalloc
// CHECK: call void @goc_shadowrelease(
int64_t two_cases(int k) {
  if (k == 1) {
    struct big x = {{k}};
    ext(&x);
    return x.v[1];
  }
  if (k == 2) {
    int64_t y = k;
    ext(&y);
    return y;
  }
  return k + 1;
}

// One of the two is always reached: the frame is allocated once, at entry.
// CHECK-LABEL: define {{.*}}@either(
// CHECK-NOT: br
// CHECK: call ptr @goc_shadowalloc(
// CHECK: br i1
// CHECK-NOT: goc_shadowalloc
// CHECK: call void @goc_shadowrelease(
int64_t either(int k) {
  if (k) {
    int64_t x = k;
    ext(&x);
    return x;
  } else {
    int64_t y = 7;
    ext(&y);
    return y;
  }
}

// A by-value parameter used in two rare cases is copied in both.
// CHECK-LABEL: define {{.*}}@byval_two(
// CHECK: call ptr @goc_shadowalloc(
// CHECK-NEXT: getelementptr
// CHECK-NEXT: call void @llvm.memcpy
// CHECK: call ptr @goc_shadowalloc(
// CHECK-NEXT: getelementptr
// CHECK-NEXT: call void @llvm.memcpy
// CHECK-NOT: call void @llvm.memcpy
// CHECK: call void @goc_shadowrelease(
int64_t byval_two(struct big b, int k) {
  if (k == 1) {
    ext(&b);
    return b.v[0];
  }
  if (k == 2) {
    ext(&b.v[1]);
    return b.v[1];
  }
  return k;
}

// With a VLA in the pool too, the frame stays at entry.
// POOL-LABEL: define {{.*}}@with_vla(
// POOL-NOT: br
// POOL: call ptr @goc_shadowalloc(
// POOL: br i1
// POOL: ret
int with_vla(int n) {
  int x = n;
  if (n > 3) {
    char v[n];
    ext(v);
    ext(&x);
  }
  return x;
}

// RUN: %goc-clang-ll -target x86_64-linux-gnu -o %t.ll %s
// RUN: %goc-color-escape -default-ptr-color=cptr %t.ll -o %t.out.ll 2>&1 | FileCheck --check-prefix=SUM %s
// SUM: sunk frames=7
// RUN: FileCheck %s < %t.out.ll
// RUN: %goc-color-escape -default-ptr-color=cptr -goc-fast-stack-alloca %t.ll -o %t.pool.ll
// RUN: FileCheck --check-prefix=POOL %s < %t.pool.ll
