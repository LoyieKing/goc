; gptr values are frame-map roots (docs/design/runtime.md §3): Go's
; collector must see a Go object C still holds at every call that may
; collect. A "goc.gptr" parameter (the color pass marks it) gets an entry
; slot in the frame map for the whole call, so the Go caller need not keep
; the object alive; a gptr-colored value, what is derived from it, and a
; pointer read out of Go memory are spilled to a root slot across each
; call they are live over. A parameter without the mark gets neither.
; RUN: %opt-goc -passes=goc-stackmap -S %s -o - | FileCheck %s

target datalayout = "e-m:e-i8:8:32-i16:16:32-i64:64-i128:128-n32:64-S128"
target triple = "aarch64-unknown-linux-gnu"

declare i64 @gc()
declare ptr @mk()

define i64 @param(ptr "goc.gptr" %p) {
  %c = call i64 @gc()
  %v = load i64, ptr %p, align 8
  %r = add i64 %v, %c
  ret i64 %r
}

; CHECK-LABEL: define i64 @param(
; CHECK: %goc.gptr.arg = alloca ptr, align 8, {{.*}}!goc.frame.words
; CHECK-NEXT: [[W:%[0-9]+]] = getelementptr i8, ptr %goc.gptr.arg, i64 0
; CHECK-NEXT: store volatile i64 0, ptr [[W]]
; CHECK-NEXT: store volatile ptr %p, ptr %goc.gptr.arg
; CHECK: call i64 @gc()

define i64 @unmarked(ptr %p) {
  %c = call i64 @gc()
  %v = load i64, ptr %p, align 8
  %r = add i64 %v, %c
  ret i64 %r
}

; CHECK-LABEL: define i64 @unmarked(
; CHECK-NOT: goc.gptr.arg
; CHECK-NOT: llvm.experimental.stackmap
; CHECK: ret i64

define i64 @walk(i64 %n) {
entry:
  %g = call ptr @mk(), !goc.color !0
  br label %loop
loop:
  %q = phi ptr [ %g, %entry ], [ %nx, %loop ]
  %i = phi i64 [ 0, %entry ], [ %i1, %loop ]
  %c = call i64 @gc()
  %f = getelementptr inbounds i8, ptr %q, i64 8
  %nx = load ptr, ptr %f, align 8
  %i1 = add i64 %i, 1
  %d = icmp ult i64 %i1, %n
  br i1 %d, label %loop, label %exit
exit:
  %v = load i64, ptr %g, align 8
  ret i64 %v
}

!0 = !{!"gptr"}

; CHECK-LABEL: define i64 @walk(
; CHECK: %g = call ptr @mk(), !goc.color
; CHECK-NEXT: store volatile ptr %g, ptr [[G:%goc.spill.root[0-9]*]]
; CHECK: %q = phi ptr
; CHECK: store volatile ptr %q, ptr [[Q:%goc.spill.root[0-9]*]]
; CHECK-NEXT: call void (i64, i32, ...) @llvm.experimental.stackmap(i64 {{[0-9]+}}, i32 0, ptr [[G]], ptr [[Q]])
; CHECK-NEXT: %c = call i64 @gc()
