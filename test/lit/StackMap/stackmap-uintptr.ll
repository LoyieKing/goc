; A stack address kept as an integer in a local uintptr_t (or a small array
; of them) is in the frame map for the whole function, and the slot starts
; zeroed, so copystack moves it like a pointer word (docs/language.md §8.5).
; Only if no word can hold anything else the runtime would reject: the slot
; does not escape, and every store is 0 or a stack address as an integer,
; possibly offset by a small constant, tagged in its low bits or aligned
; down. A slot that also gets a small integer, an unknown difference, or a
; heap address, or whose address escapes, gets nothing.
; RUN: %opt-goc -passes=goc-stackmap -S %s -o - | FileCheck %s

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

declare void @grow()
declare void @fill(ptr)
declare ptr @malloc(i64)

define i64 @array(i64 %i) {
entry:
  %buf = alloca [8 x i64], align 16
  %u = alloca [4 x i64], align 16
  %b1 = getelementptr inbounds [8 x i64], ptr %buf, i64 0, i64 1
  %a1 = ptrtoint ptr %b1 to i64
  %tag = or i64 %a1, 1
  store i64 %tag, ptr %u, align 8
  %ai = getelementptr inbounds [8 x i64], ptr %buf, i64 0, i64 %i
  %pi = ptrtoint ptr %ai to i64
  %al = add i64 %pi, 7
  %down = and i64 %al, -8
  %ui = getelementptr inbounds [4 x i64], ptr %u, i64 0, i64 %i
  store i64 %down, ptr %ui, align 8
  %u3 = getelementptr inbounds [4 x i64], ptr %u, i64 0, i64 3
  store i64 0, ptr %u3, align 8
  call void @grow()
  %r = load i64, ptr %ui, align 8
  ret i64 %r
}

; CHECK-LABEL: define i64 @array(
; CHECK: %u = alloca [4 x i64], align 16, {{.*}}!goc.frame.words [[UW:![0-9]+]]
; CHECK-NEXT: [[Z0:%[0-9]+]] = getelementptr i8, ptr %u, i64 0
; CHECK-NEXT: store volatile i64 0, ptr [[Z0]]
; CHECK: [[Z3:%[0-9]+]] = getelementptr i8, ptr %u, i64 24
; CHECK-NEXT: store volatile i64 0, ptr [[Z3]]

define i64 @small_int(i64 %n) {
entry:
  %buf = alloca [8 x i64], align 16
  %u = alloca i64, align 8
  %pi = ptrtoint ptr %buf to i64
  store i64 %pi, ptr %u, align 8
  store i64 5, ptr %u, align 8
  call void @grow()
  %r = load i64, ptr %u, align 8
  ret i64 %r
}

; CHECK-LABEL: define i64 @small_int(
; CHECK: %u = alloca i64, align 8{{$}}

define i64 @difference(i64 %x) {
entry:
  %buf = alloca [8 x i64], align 16
  %u = alloca i64, align 8
  %pi = ptrtoint ptr %buf to i64
  %d = sub i64 %pi, %x
  store i64 %d, ptr %u, align 8
  call void @grow()
  %r = load i64, ptr %u, align 8
  ret i64 %r
}

; CHECK-LABEL: define i64 @difference(
; CHECK: %u = alloca i64, align 8{{$}}

define i64 @heap() {
entry:
  %u = alloca i64, align 8
  %h = call ptr @malloc(i64 16)
  %hi = ptrtoint ptr %h to i64
  store i64 %hi, ptr %u, align 8
  call void @grow()
  %r = load i64, ptr %u, align 8
  ret i64 %r
}

; CHECK-LABEL: define i64 @heap(
; CHECK: %u = alloca i64, align 8{{$}}

define i64 @escapes() {
entry:
  %buf = alloca [8 x i64], align 16
  %u = alloca i64, align 8
  %pi = ptrtoint ptr %buf to i64
  store i64 %pi, ptr %u, align 8
  call void @fill(ptr %u)
  %r = load i64, ptr %u, align 8
  ret i64 %r
}

; CHECK-LABEL: define i64 @escapes(
; CHECK-NOT: %u = alloca i64, align 8, {{.*}}goc.frame.words
; CHECK: ret i64

; CHECK: [[UW]] = !{!"goc.frame.words", i64 {{[0-9]+}}, i64 0, i64 8, i64 16, i64 24}
