; Dynamic allocas and VLA scopes are lowered before coloring: alloca(n) and
; a VLA of any element type to goc_dynalloc(count * sizeof(T)), clang's
; stacksave / stackrestore pair to goc_dynsave / goc_dynrestore on the same
; scope, and goc_dynrelease before every return. goc-uptr-inline then gives
; each call a pool or malloc body.
; RUN: %goc-color-escape %s -o %t.ll -default-ptr-color=cptr 2>%t.err
; RUN: FileCheck %s < %t.ll
; RUN: FileCheck --check-prefix=SUMMARY %s < %t.err
; RUN: %opt-goc -passes=goc-uptr-inline -goc-fast-stack-alloca -S %t.ll -o - | FileCheck --check-prefix=POOL %s
; RUN: %opt-goc -passes=goc-uptr-inline -S %t.ll -o - | FileCheck --check-prefix=HEAP %s

target triple = "x86_64-unknown-linux-gnu"

declare void @use(ptr)
declare ptr @llvm.stacksave.p0()
declare void @llvm.stackrestore.p0(ptr)

; for (...) { int a[n]; use(a); }
define void @vla_loop(i64 %n, i64 %iters) {
entry:
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %next, %loop ]
  %mark = call ptr @llvm.stacksave.p0()
  %a = alloca i32, i64 %n, align 16
  call void @use(ptr %a)
  call void @llvm.stackrestore.p0(ptr %mark)
  %next = add i64 %i, 1
  %done = icmp eq i64 %next, %iters
  br i1 %done, label %exit, label %loop
exit:
  ret void
}

; CHECK-LABEL: define void @vla_loop(
; CHECK: %goc.dynalloc.head = alloca ptr
; CHECK: store ptr null, ptr %goc.dynalloc.head
; CHECK: %goc.dynsave = call ptr @goc_dynsave(ptr %goc.dynalloc.head)
; CHECK: call { i64, i1 } @llvm.umul.with.overflow.i64(i64 %n, i64 4)
; CHECK: select i1 %{{.*}}, i64 -1, i64 %{{.*}}
; CHECK: %goc.dynalloc = call ptr @goc_dynalloc(i64 %{{.*}}, ptr %goc.dynalloc.head)
; CHECK: call void @use(ptr %goc.dynalloc)
; CHECK: call void @goc_dynrestore(ptr %goc.dynalloc.head, ptr %goc.dynsave)
; CHECK-NOT: llvm.stack
; CHECK: call void @goc_dynrelease(ptr %goc.dynalloc.head)
; CHECK-NEXT: ret void

; alloca(n): i8, no multiply.
define void @plain(i64 %n) {
entry:
  %p = alloca i8, i64 %n, align 16
  call void @use(ptr %p)
  ret void
}

; CHECK-LABEL: define void @plain(
; CHECK-NOT: umul
; CHECK: call ptr @goc_dynalloc(i64 %n, ptr %goc.dynalloc.head)
; CHECK: call void @goc_dynrelease(

; SUMMARY: scoped dynamic allocas=2

; The pool: one per goroutine, found through the table by g. Save pushes the
; function's header first if it has none and reads the cursor; restore
; checks the mark and writes it back; release gives the entry back at cursor
; 0. A goroutine that does not own its home slot takes the cold claim path
; (a CAS on the owner word).
; POOL: @goc.alloca.tab = linkonce hidden global [16384 x [4 x i64]] zeroinitializer, align 64
; POOL: c"goc FATAL uptr: alloca pool table full
; POOL: c"goc FATAL uptr: alloca pool watermark corrupt\0A\00"
; POOL-LABEL: define internal ptr @goc.inline.dynsave(
; POOL: call ptr @goc.inline.dynalloc(i64 0, ptr %0)
; POOL-LABEL: define internal ptr @goc.inline.dynalloc(
; POOL: load atomic i64, ptr %{{.*}} monotonic
; POOL: call ptr @goc.alloca.claim(
; POOL-LABEL: define internal ptr @goc.alloca.claim(
; POOL: cmpxchg ptr %{{.*}}, i64 0, i64 %0 acq_rel monotonic
; POOL-LABEL: define internal void @goc.inline.dynrestore(
; POOL: call void @goc.uptr.fatal(
; POOL-LABEL: define internal void @goc.inline.dynrelease(
; POOL: store atomic i64 0, ptr %{{.*}} release

; The heap: restore frees the chain down to the mark, FATAL if it is not on it.
; HEAP-NOT: goc.alloca.pool
; HEAP: c"goc FATAL uptr: dynamic alloca mark not in scope\0A\00"
; HEAP-LABEL: define internal ptr @goc.inline.dynsave.heap(
; HEAP: load ptr, ptr %0
; HEAP-LABEL: define internal void @goc.inline.dynrestore.heap(
; HEAP: call void @free(
; HEAP: store ptr %1, ptr %0
