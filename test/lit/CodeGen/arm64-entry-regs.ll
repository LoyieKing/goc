; What an AAPCS64 entry register holds when the morestack block saves it.
; The sret buffer is x8 (bit 8), so the first argument is still x0. A small
; struct arrives as [2 x i64] and may hide a pointer: it is not in the pointer
; mask; the block itself moves the saved words that lie in the old stack.
; RUN: %goc-llc -O2 -relocation-model=static -mtriple=aarch64-unknown-linux-gnu \
; RUN:   -mattr=+reserve-x28 -frame-pointer=all -disable-tail-calls \
; RUN:   -function-sections -goc-profile=goabi1-arm64 -goc-tables %t.tables.s %s -o - \
; RUN:   | FileCheck %s
; RUN: FileCheck --check-prefix=TABLES %s < %t.tables.s

target triple = "aarch64-unknown-linux-gnu"

%trip = type { i64, i64, i64 }
declare void @tick()

define void @mk(ptr sret(%trip) align 8 %out, i32 %n, ptr %p) {
  call void @tick()
  %v = load i64, ptr %p, align 8
  store i64 %v, ptr %out, align 8
  ret void
}

define i64 @view([2 x i64] %v, ptr %q) {
  call void @tick()
  %w = extractvalue [2 x i64] %v, 0
  %p = inttoptr i64 %w to ptr
  %a = load i64, ptr %p, align 8
  %b = load i64, ptr %q, align 8
  %r = add i64 %a, %b
  ret i64 %r
}

; x8 is saved first, and no argument word needs the block's own repair.
; CHECK-LABEL: mk:
; CHECK:       stp x8, x9, [sp, #-16]!
; CHECK:       stp x0, x1, [sp, #-16]!
; CHECK:       bl runtime.morestack_noctxt
; CHECK-NOT:   csel
; CHECK:       b .LBB

; CHECK-LABEL: view:
; CHECK:       stp x8, x9, [sp, #-16]!
; CHECK:       mov x9, sp
; CHECK:       str x9, [sp, #8]
; CHECK:       bl runtime.morestack_noctxt
; CHECK:       ldr x9, [sp, #8]
; CHECK:       ldr x12, [sp, #336]
; CHECK:       csel x12, x13, x12, lo
; CHECK-NEXT:  str x12, [sp, #336]
; CHECK:       ldr x12, [sp, #344]
; CHECK:       csel x12, x13, x12, lo
; CHECK-NEXT:  str x12, [sp, #344]
; CHECK-NOT:   csel

; mk: x1 and x8 (258); view: x2 (4).
; TABLES:      .uleb128 258
; TABLES:      .uleb128 4
