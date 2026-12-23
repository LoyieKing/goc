; Operations the backend would turn into calls of library functions become
; calls in the IR before the stack maps are made (SMLibcalls.cpp): the stack
; may move in such a call, so what lives across it needs a stack map there.
; What the target does inline stays: a division of i128 by a constant at -O2,
; floor with SSE4.1.
; RUN: %opt-goc -passes=goc-stackmap -S %s -o - | FileCheck %s
; RUN: %opt-goc -passes=goc-stackmap -goc-arg-slots -S %s -o - | FileCheck --check-prefix=O0 %s

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

%struct.ref = type { i64, ptr, i64, ptr }

declare void @fill(ptr, ptr)
declare double @floor(double) #1

; A pointer read from a struct in this frame lives across the conversion.
define i64 @conv(i128 %a, ptr %out) {
  %x = alloca i64, align 8
  %t = alloca %struct.ref, align 8
  call void @fill(ptr %t, ptr %x)
  %pf = getelementptr inbounds %struct.ref, ptr %t, i32 0, i32 1
  %p = load ptr, ptr %pf, align 8
  %d = sitofp i128 %a to double
  store double %d, ptr %out, align 8
  %v = load i64, ptr %p, align 8
  ret i64 %v
}

; CHECK-LABEL: define i64 @conv(
; CHECK: %p = load ptr
; CHECK-NEXT: store volatile ptr %p, ptr %goc.spill.root
; CHECK-NEXT: call void {{.*}}@llvm.experimental.stackmap({{.*}}ptr %goc.spill.root)
; CHECK-NEXT: %d = call double @__floattidf(i128 %a) #[[NB:[0-9]+]]
; CHECK-NEXT: %goc.spill.reload = load volatile ptr, ptr %goc.spill.root

define i128 @div(i128 %a, i128 %b) {
  %q = sdiv i128 %a, %b
  %r = urem i128 %a, 10
  %s = add i128 %q, %r
  ret i128 %s
}

; CHECK-LABEL: define i128 @div(
; CHECK: %q = call i128 @__divti3(i128 %a, i128 %b)
; CHECK: %r = urem i128 %a, 10
; O0-LABEL: define i128 @div(
; O0: %q = call i128 @__divti3(i128 %a, i128 %b)
; O0: %r = call i128 @__umodti3(i128 %a, i128 10)

define i100 @bitint(i100 %a, i100 %b) {
  %q = sdiv i100 %a, %b
  ret i100 %q
}

; CHECK-LABEL: define i100 @bitint(
; CHECK: [[A:%[0-9]+]] = sext i100 %a to i128
; CHECK: [[B:%[0-9]+]] = sext i100 %b to i128
; CHECK: [[Q:%[0-9]+]] = call i128 @__divti3(i128 [[A]], i128 [[B]])
; CHECK: trunc i128 [[Q]] to i100

define double @math(double %a, double %b) {
  %r = frem double %a, %b
  %f = call double @llvm.floor.f64(double %r)
  %g = call double @floor(double %f)
  ret double %g
}

; CHECK-LABEL: define double @math(
; CHECK: %r = call double @fmod(double %a, double %b)
; CHECK: %f = call double @floor(double %r)
; CHECK: %g = call double @floor(double %f) #[[NB2:[0-9]+]]

define double @math_sse41(double %a) #0 {
  %f = call double @llvm.floor.f64(double %a)
  ret double %f
}

; CHECK-LABEL: define double @math_sse41(
; CHECK: %f = call double @llvm.floor.f64(double %a)

define i64 @saturate(double %a) {
  %r = call i128 @llvm.fptosi.sat.i128.f64(double %a)
  %t = trunc i128 %r to i64
  ret i64 %t
}

; CHECK-LABEL: define i64 @saturate(
; CHECK: call i128 @__fixdfti(double %a)
; CHECK: fcmp ult double %a
; CHECK: fcmp ogt double %a
; CHECK: fcmp uno double %a, %a

define half @half(half %a, half %b) {
  %s = fadd half %a, %b
  ret half %s
}

; CHECK-LABEL: define half @half(
; CHECK: call float @__extendhfsf2(half %a)
; CHECK: call float @__extendhfsf2(half %b)
; CHECK: fadd float
; CHECK: call half @__truncsfhf2(float

define fp128 @quad(fp128 %a, fp128 %b) {
  %s = fmul fp128 %a, %b
  %c = fcmp olt fp128 %s, %a
  %r = select i1 %c, fp128 %s, fp128 %b
  ret fp128 %r
}

; CHECK-LABEL: define fp128 @quad(
; CHECK: %s = call fp128 @__multf3(fp128 %a, fp128 %b)
; CHECK: [[LT:%[0-9]+]] = call i32 @__lttf2(fp128 %s, fp128 %a)
; CHECK: %c = icmp slt i32 [[LT]], 0

declare double @llvm.floor.f64(double)
declare i128 @llvm.fptosi.sat.i128.f64(double)

attributes #0 = { "target-features"="+sse4.1" }
attributes #1 = { memory(none) }

; CHECK: attributes #[[NB]] = { nobuiltin nounwind }
; CHECK: attributes #[[NB2]] = { nobuiltin }
