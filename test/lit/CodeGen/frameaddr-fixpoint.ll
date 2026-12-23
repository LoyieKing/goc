; The frame-address repair of both backends finds by iteration which registers
; may hold a stack address. A difference of two such addresses is an integer,
; one of an address and an integer is not: in a loop like n = p - n the answer
; for n turned over with every round, and the arm64 one never finished.
; RUN: %goc-llc -O1 -mtriple=aarch64-unknown-linux-gnu -frame-pointer=all -enable-shrink-wrap=false -mattr=+reserve-x28,+reserve-x18 -goc-sym-abi=0 -goc-profile=goabi1-arm64 -goc-tables %t.s -filetype=asm -o - %s | FileCheck %s
; RUN: %goc-llc -O2 -mtriple=x86_64-unknown-linux-gnu -march=x86-64 -frame-pointer=all -disable-tail-calls -filetype=asm -o - %s | FileCheck %s
; CHECK-LABEL: f.impl:

declare void @g(ptr, i64)

define i64 @f.impl(i64 %m) "frame-pointer"="all" {
entry:
  %goc.oldfp = alloca i64, align 8, !goc.root !0
  %a = alloca [16 x i64], align 8
  %p = ptrtoint ptr %a to i64
  br label %loop
loop:
  %n = phi i64 [ 7, %entry ], [ %d, %loop ]
  %i = phi i64 [ 0, %entry ], [ %i1, %loop ]
  %d = sub i64 %p, %n
  %i1 = add i64 %i, 1
  %c = icmp eq i64 %i1, %m
  br i1 %c, label %out, label %loop
out:
  call void @g(ptr %a, i64 %d)
  ret i64 %d
}

!0 = !{!"oldfp"}
