; What the repair after a call may correct when the stack moved. The old and
; the new stack can overlap in part, so a word that Go corrected already must
; not be corrected again. Go does it for the saved x29 (in the stack map) and,
; from Go 1.21 on, for the word at entry SP - 8 of every frame. So x30 is saved
; there, a code address, whatever else the function saves: not x19, which the
; caller corrects, and no local, for which PEI would use a hole. And no save
; slot is corrected here.
; RUN: %goc-llc -O2 -relocation-model=static -mtriple=aarch64-unknown-linux-gnu \
; RUN:   -mattr=+reserve-x28 -frame-pointer=all -disable-tail-calls \
; RUN:   -function-sections -goc-profile=goabi1-arm64 -goc-tables %t.tables.s %s -o - \
; RUN:   | FileCheck %s

target triple = "aarch64-unknown-linux-gnu"

declare void @tick()
declare void @use(ptr)

define i64 @odd(ptr %p) {
  call void @tick()
  %v = load i64, ptr %p, align 8
  ret i64 %v
}

; CHECK-LABEL: odd:
; CHECK:       sub sp, sp, #48
; CHECK:       str x19, [sp, #16]
; CHECK:       stp x29, x30, [sp, #32]
; CHECK:       bl tick
; CHECK:       b.ne
; CHECK:       csel x19, x10, x19, lo
; CHECK-NOT:   csel
; CHECK:       b .LBB

define i64 @even(ptr %p, ptr %q) {
  call void @tick()
  %v = load i64, ptr %p, align 8
  %w = load i64, ptr %q, align 8
  %r = add i64 %v, %w
  ret i64 %r
}

; CHECK-LABEL: even:
; CHECK:       sub sp, sp, #48
; CHECK:       stp x20, x19, [sp, #16]
; CHECK:       stp x29, x30, [sp, #32]
; CHECK:       bl tick
; CHECK:       csel x19, x10, x19, lo
; CHECK:       csel x20, x10, x20, lo
; CHECK-NOT:   csel
; CHECK:       b .LBB

; A spare register is saved for the large frame.
define i64 @big(ptr %p) {
  %a = alloca [40000 x i8], align 8
  call void @use(ptr %a)
  %v = load i64, ptr %p, align 8
  ret i64 %v
}

; CHECK-LABEL: big:
; CHECK:       stp x27, x19, [sp, #-32]!
; CHECK:       stp x29, x30, [sp, #16]
