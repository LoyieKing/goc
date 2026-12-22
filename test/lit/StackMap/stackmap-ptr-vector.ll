; -O2 can gather pointers into a vector (the same pointer stored in four
; fields) and keep it across a call. Neither the frame map nor the register
; repair looks into vectors, so a use behind a safepoint takes a vector
; rebuilt there from the scalar elements, each of which is rooted.
; RUN: %opt-goc -passes=goc-stackmap -S %s -o - | FileCheck %s

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

declare i64 @grow(i64)

define void @splat(ptr byval({ i64, ptr }) align 8 %v, ptr %out) {
  %pf = getelementptr inbounds i8, ptr %v, i64 8
  %p = load ptr, ptr %pf, align 8
  %i = insertelement <2 x ptr> poison, ptr %p, i64 0
  %s = shufflevector <2 x ptr> %i, <2 x ptr> poison, <2 x i32> zeroinitializer
  store <2 x ptr> %s, ptr %out, align 8
  %g = call i64 @grow(i64 24)
  %o2 = getelementptr inbounds i8, ptr %out, i64 16
  store <2 x ptr> %s, ptr %o2, align 8
  ret void
}

; A vector not live across a call is left alone.
define void @nocall(ptr %p, ptr %out) {
  %i = insertelement <2 x ptr> poison, ptr %p, i64 0
  %s = shufflevector <2 x ptr> %i, <2 x ptr> poison, <2 x i32> zeroinitializer
  store <2 x ptr> %s, ptr %out, align 8
  ret void
}

; CHECK-LABEL: define void @splat(
; CHECK: %goc.spill.root = alloca ptr
; CHECK: %p = load ptr, ptr %pf
; CHECK-NEXT: store volatile ptr %p, ptr %goc.spill.root
; CHECK: store <2 x ptr> %s, ptr %out
; CHECK: call i64 @grow(i64 24)
; CHECK-NEXT: [[R:%goc.spill.reload[0-9]*]] = load volatile ptr, ptr %goc.spill.root
; CHECK: [[V1:%[0-9]+]] = insertelement <2 x ptr> poison, ptr [[R]], i64 0
; CHECK-NEXT: [[V2:%[0-9]+]] = insertelement <2 x ptr> [[V1]], ptr [[R]], i64 1
; CHECK-NEXT: store <2 x ptr> [[V2]], ptr %o2

; CHECK-LABEL: define void @nocall(
; CHECK-NOT: goc.spill
; CHECK: store <2 x ptr> %s, ptr %out
; CHECK-NEXT: ret void
