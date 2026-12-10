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

; The pool: save reads the cursor, restore checks the mark and writes it back.
; POOL: @goc.alloca.pool = linkonce hidden global [16777216 x i8] zeroinitializer, align 16
; POOL: @goc.alloca.off = linkonce hidden global i64 0, align 8
; POOL: c"goc FATAL uptr: alloca pool watermark corrupt\0A\00"
; POOL-LABEL: define internal ptr @goc.inline.dynsave(
; POOL: load i64, ptr @goc.alloca.off
; POOL-LABEL: define internal void @goc.inline.dynrestore(
; POOL: icmp uge ptr %1, @goc.alloca.pool
; POOL: call void @goc.uptr.fatal(
; POOL: store i64 %{{.*}}, ptr @goc.alloca.off

; The heap: restore frees the chain down to the mark, FATAL if it is not on it.
; HEAP-NOT: goc.alloca.pool
; HEAP: c"goc FATAL uptr: dynamic alloca mark not in scope\0A\00"
; HEAP-LABEL: define internal ptr @goc.inline.dynsave.heap(
; HEAP: load ptr, ptr %0
; HEAP-LABEL: define internal void @goc.inline.dynrestore.heap(
; HEAP: call void @free(
; HEAP: store ptr %1, ptr %0
