; Small structs reach a function as odd-width integers (i24, i40) and small
; vectors. The stack check still knows which registers hold pointers: here
; the third integer register, after i24 and i40; <2 x float> takes none.
; RUN: %goc-llc -O2 -relocation-model=pic -march=x86-64 -frame-pointer=all \
; RUN:   -disable-tail-calls -function-sections -goc-tables %t.tables.s %s -o - \
; RUN:   | FileCheck %s

target triple = "x86_64-unknown-linux-gnu"

declare void @fill(ptr, ptr)

define void @odd(i24 %a, <2 x float> %v, i40 %b, ptr %p) {
  %buf = alloca [4 x i32], align 16
  call void @fill(ptr %buf, ptr %p)
  ret void
}

; CHECK-LABEL: odd:
; CHECK: cmpq 16(%r11), %rsp
; CHECK: callq runtime.morestack
