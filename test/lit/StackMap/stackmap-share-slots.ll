; Values whose lives do not overlap share a goc.spill.root slot; values live
; at the same time do not (shareRootSlots, SMStackMap.cpp).
; RUN: %opt-goc -passes=goc-stackmap -S %s -o - | FileCheck %s

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

%struct.ref = type { i64, ptr, i64, ptr }

declare void @fill(ptr, ptr)
declare i64 @grow(i64)

; %p dies before %q is read.
define i64 @apart(i64 %d) {
  %x = alloca i64, align 8
  %t = alloca %struct.ref, align 8
  call void @fill(ptr %t, ptr %x)
  %pf = getelementptr inbounds %struct.ref, ptr %t, i32 0, i32 1
  %p = load ptr, ptr %pf, align 8
  %g1 = call i64 @grow(i64 %d)
  %v1 = load i64, ptr %p, align 8
  %qf = getelementptr inbounds %struct.ref, ptr %t, i32 0, i32 3
  %q = load ptr, ptr %qf, align 8
  %g2 = call i64 @grow(i64 %v1)
  %v2 = load i64, ptr %q, align 8
  ret i64 %v2
}

; CHECK-LABEL: define i64 @apart(
; CHECK: %goc.spill.root = alloca ptr
; CHECK-NOT: alloca ptr
; CHECK: store volatile ptr %p, ptr %goc.spill.root
; CHECK: store volatile ptr %q, ptr %goc.spill.root

; Both live across the second call.
define i64 @together(i64 %d) {
  %x = alloca i64, align 8
  %t = alloca %struct.ref, align 8
  call void @fill(ptr %t, ptr %x)
  %pf = getelementptr inbounds %struct.ref, ptr %t, i32 0, i32 1
  %p = load ptr, ptr %pf, align 8
  %g1 = call i64 @grow(i64 %d)
  %qf = getelementptr inbounds %struct.ref, ptr %t, i32 0, i32 3
  %q = load ptr, ptr %qf, align 8
  %g2 = call i64 @grow(i64 %g1)
  %v1 = load i64, ptr %p, align 8
  %v2 = load i64, ptr %q, align 8
  %s = add i64 %v1, %v2
  ret i64 %s
}

; CHECK-LABEL: define i64 @together(
; CHECK-DAG: [[RP:%goc.spill.root[0-9]*]] = alloca ptr
; CHECK-DAG: [[RQ:%goc.spill.root[0-9]*]] = alloca ptr
; CHECK: store volatile ptr %p, ptr [[RP]]
; CHECK: store volatile ptr %q, ptr [[RQ]]
; CHECK: call void {{.*}}@llvm.experimental.stackmap({{.*}}ptr [[RP]], ptr [[RQ]])
