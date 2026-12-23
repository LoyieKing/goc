; A read of g is not kept across a call: each stretch of a block without a
; safepoint reads it again next to its first use (a move from x28 on arm64,
; one load from FS:-8 on amd64), so no register holds it for the whole
; function.
; RUN: %opt-goc -passes=goc-stackmap -S %s -o - | FileCheck %s

target triple = "x86_64-unknown-linux-gnu"

declare void @callee()

define i64 @f(i1 %c) {
entry:
  %g = call i64 asm "movq %fs:-8, $0", "=r"() #0
  %p = inttoptr i64 %g to ptr
  %hi = getelementptr i8, ptr %p, i64 8
  %a = load volatile i64, ptr %hi
  %b = load volatile i64, ptr %p
  call void @callee()
  %d = load volatile i64, ptr %hi
  br i1 %c, label %then, label %join
then:
  call void @callee()
  br label %join
join:
  %x = phi i64 [ %g, %entry ], [ 0, %then ]
  %s1 = add i64 %a, %b
  %s2 = add i64 %s1, %d
  %s3 = add i64 %s2, %x
  ret i64 %s3
}

attributes #0 = { nounwind willreturn memory(none) }

; CHECK-LABEL: define i64 @f(
; CHECK: asm "movq %fs:-8, $0"
; CHECK-NOT: asm "movq
; CHECK: call void @callee()
; CHECK: %[[G:.*]] = call i64 asm "movq %fs:-8, $0"
; CHECK-NOT: asm "movq
; CHECK: br i1 %c
; CHECK: then:
; CHECK-NOT: asm "movq
; CHECK: phi i64 [ %[[G]], %entry ], [ 0, %then ]
