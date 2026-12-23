; Inlining a C++ function with an sret or noalias argument leaves an
; llvm.experimental.noalias.scope.decl. It generates no code: no stack map,
; no safepoint, and its metadata operand is not an outgoing argument.
; RUN: %opt-goc -passes=goc-stackmap -S %s -o - | FileCheck %s

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

declare void @llvm.experimental.noalias.scope.decl(metadata)
declare i64 @f(i64, i64, i64, i64, i64, i64, ptr)

; CHECK-LABEL: define i64 @g(
; CHECK-NOT: stackmap
; CHECK: call void @llvm.experimental.noalias.scope.decl(
; CHECK: call i64 @f(
define i64 @g(ptr %p) {
  call void @llvm.experimental.noalias.scope.decl(metadata !0)
  %r = call i64 @f(i64 0, i64 0, i64 0, i64 0, i64 0, i64 0, ptr %p)
  ret i64 %r
}

!0 = !{!1}
!1 = distinct !{!1, !2}
!2 = distinct !{!2}
