; A callee can store a stack pointer into a struct in this frame
; (docs/language.md §8.4): fill(&t, &x), an sret result. Every pointer
; field of a frame object whose address reaches a call is in the frame map
; for the whole function and starts zeroed; scalar fields are not. A
; pointer read back from such a field, a pointer member of a struct result
; returned in registers, and a pointer loaded through a parameter that
; points into the caller's frame are rooted across later calls. So is what is
; read through those pointers, at any depth, also by way of a local. A struct
; that never escapes and only holds constants gets nothing.
; RUN: %opt-goc -passes=goc-stackmap -S %s -o - | FileCheck %s

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

%struct.ref = type { i64, ptr, i64, ptr }

declare void @fill(ptr, ptr)
declare void @make(ptr sret(%struct.ref), ptr)
declare { ptr, i64 } @small(ptr)
declare i64 @grow(i64)

define i64 @out_param(i64 %d) {
  %x = alloca i64, align 8
  %t = alloca %struct.ref, align 8
  store i64 1, ptr %x, align 8
  call void @fill(ptr %t, ptr %x)
  %pf = getelementptr inbounds %struct.ref, ptr %t, i32 0, i32 1
  %p = load ptr, ptr %pf, align 8
  %g = call i64 @grow(i64 %d)
  %v = load i64, ptr %p, align 8
  ret i64 %v
}

; CHECK-LABEL: define i64 @out_param(
; CHECK: %goc.spill.root = alloca ptr
; CHECK: %t = alloca %struct.ref, align 8, {{.*}}!goc.frame.words [[REFW:![0-9]+]]
; CHECK-NEXT: [[W1:%[0-9]+]] = getelementptr i8, ptr %t, i64 8
; CHECK-NEXT: store volatile i64 0, ptr [[W1]]
; CHECK-NEXT: [[W3:%[0-9]+]] = getelementptr i8, ptr %t, i64 24
; CHECK-NEXT: store volatile i64 0, ptr [[W3]]
; CHECK: call void @fill(ptr %t, ptr %x)
; CHECK: %p = load ptr
; CHECK-NEXT: store volatile ptr %p, ptr %goc.spill.root
; CHECK-NEXT: call void {{.*}}@llvm.experimental.stackmap({{.*}}ptr %goc.spill.root)
; CHECK: %goc.spill.reload = load volatile ptr, ptr %goc.spill.root
; CHECK-NEXT: load i64, ptr %goc.spill.reload

define i64 @sret(i64 %d) {
  %x = alloca i64, align 8
  %t = alloca %struct.ref, align 8
  call void @make(ptr sret(%struct.ref) %t, ptr %x)
  %g = call i64 @grow(i64 %d)
  %qf = getelementptr inbounds %struct.ref, ptr %t, i32 0, i32 3
  %q = load ptr, ptr %qf, align 8
  %v = load i64, ptr %q, align 8
  ret i64 %v
}

; CHECK-LABEL: define i64 @sret(
; CHECK: %t = alloca %struct.ref, align 8, {{.*}}!goc.frame.words [[REFW]]
; CHECK: call void @make(ptr sret(%struct.ref) %t

define i64 @regs(i64 %d) {
  %x = alloca i64, align 8
  %r = call { ptr, i64 } @small(ptr %x)
  %p = extractvalue { ptr, i64 } %r, 0
  %g = call i64 @grow(i64 %d)
  %v = load i64, ptr %p, align 8
  ret i64 %v
}

; CHECK-LABEL: define i64 @regs(
; CHECK: %p = extractvalue { ptr, i64 } %r, 0
; CHECK-NEXT: store volatile ptr %p, ptr %goc.spill.root
; CHECK: %goc.spill.reload = load volatile ptr, ptr %goc.spill.root

define internal i64 @read_back(ptr %pp, i64 %d) {
  %p = load ptr, ptr %pp, align 8
  %g = call i64 @grow(i64 %d)
  %v = load i64, ptr %p, align 8
  ret i64 %v
}

; CHECK-LABEL: define internal i64 @read_back(
; CHECK: %p = load ptr, ptr %pp
; CHECK-NEXT: store volatile ptr %p, ptr %goc.spill.root
; CHECK: %goc.spill.reload = load volatile ptr, ptr %goc.spill.root

define i64 @ptr_out(i64 %d) {
  %x = alloca i64, align 8
  %p = alloca ptr, align 8
  store ptr %x, ptr %p, align 8
  %v = call i64 @read_back(ptr %p, i64 %d)
  ret i64 %v
}

; CHECK-LABEL: define i64 @ptr_out(
; CHECK: %p = alloca ptr, align 8, {{.*}}!goc.frame.words

; Go may be the caller: nothing here shows that %c points to a stack.
define i64 @deep(ptr %c, i64 %d) {
  %b = load ptr, ptr %c, align 8
  %af = getelementptr inbounds i8, ptr %b, i64 8
  %a = load ptr, ptr %af, align 8
  %x = load ptr, ptr %a, align 8
  %g = call i64 @grow(i64 %d)
  %v = load i64, ptr %x, align 8
  ret i64 %v
}

; CHECK-LABEL: define i64 @deep(
; CHECK: %x = load ptr, ptr %a
; CHECK-NEXT: store volatile ptr %x, ptr %goc.spill.root
; CHECK: %goc.spill.reload = load volatile ptr, ptr %goc.spill.root
; CHECK-NEXT: load i64, ptr %goc.spill.reload

define i64 @deep_local(ptr %c, i64 %d) {
  %copy = alloca %struct.ref, align 8
  %var = alloca ptr, align 8
  %b = load ptr, ptr %c, align 8
  call void @llvm.memcpy.p0.p0.i64(ptr %copy, ptr %b, i64 32, i1 false)
  %pf = getelementptr inbounds %struct.ref, ptr %copy, i32 0, i32 1
  %a = load ptr, ptr %pf, align 8
  store ptr %a, ptr %var, align 8
  %g = call i64 @grow(i64 %d)
  %a2 = load ptr, ptr %var, align 8
  %x = load ptr, ptr %a2, align 8
  %h = call i64 @grow(i64 %d)
  %v = load i64, ptr %x, align 8
  ret i64 %v
}

declare void @llvm.memcpy.p0.p0.i64(ptr, ptr, i64, i1)

; CHECK-LABEL: define i64 @deep_local(
; CHECK: store ptr %a, ptr %var, align 8, !goc.frame.words
; CHECK: %x = load ptr
; CHECK-NEXT: store volatile ptr %x, ptr [[XR:%goc.spill.root[0-9]*]]
; CHECK: [[X:%goc.spill.reload[0-9]*]] = load volatile ptr, ptr [[XR]]
; CHECK-NEXT: load i64, ptr [[X]]

define i64 @local_only(i64 %d) {
  %t = alloca %struct.ref, align 8
  %pf = getelementptr inbounds %struct.ref, ptr %t, i32 0, i32 1
  store ptr null, ptr %pf, align 8
  %g = call i64 @grow(i64 %d)
  %p = load ptr, ptr %pf, align 8
  %c = icmp eq ptr %p, null
  %r = zext i1 %c to i64
  ret i64 %r
}

; CHECK-LABEL: define i64 @local_only(
; CHECK-NOT: goc.frame.words
; CHECK-NOT: goc.spill.root
; CHECK: ret i64

; CHECK: [[REFW]] = !{!"goc.frame.words", i64 0, i64 8, i64 24}
