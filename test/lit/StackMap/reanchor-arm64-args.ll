; On arm64, goc-reanchor gives a pointer argument that arrives in x0-x7 no
; arganchor slot: goc-llc's GocA64FrameAddrFix treats those registers as
; possible frame addresses from entry and rebases the register or spill slot
; holding the value after a call that moved the stack. An argument the rule
; (goc::a64ArgXReg) cannot place in x0-x7 keeps its anchor: the ninth
; integer/pointer argument (on the stack), sret (x8), and anything after an
; aggregate. On x86-64 every pointer argument keeps it.
; RUN: %opt-goc -passes=goc-reanchor -S %s -o - | FileCheck %s
; RUN: sed 's/aarch64-unknown-linux-gnu/x86_64-unknown-linux-gnu/' %s \
; RUN:   | %opt-goc -passes=goc-reanchor -S -o - | FileCheck --check-prefix=X86 %s

target triple = "aarch64-unknown-linux-gnu"

declare void @slow()

define i64 @inreg(ptr %p, double %d, i64 %n) {
  call void @slow()
  %v = load i64, ptr %p, align 8
  ret i64 %v
}
; CHECK-LABEL: define i64 @inreg(
; CHECK-NOT:   goc.arganchor
; CHECK:       ret i64
; X86-LABEL:   define i64 @inreg(
; X86:         store volatile ptr %p, ptr %goc.arganchor

; Eight integer/pointer arguments fill x0-x7 (the double goes in d0).
define i64 @ninth(ptr %a, i64 %b, i64 %c, double %x, i64 %d, i64 %e, i64 %f, i64 %g, ptr %h, ptr %i) {
  call void @slow()
  %v = load i64, ptr %h, align 8
  %w = load i64, ptr %i, align 8
  %s = add i64 %v, %w
  ret i64 %s
}
; CHECK-LABEL: define i64 @ninth(
; CHECK:       %goc.arganchor = alloca ptr
; CHECK-NOT:   alloca ptr
; CHECK:       store volatile ptr %i, ptr %goc.arganchor
; CHECK-NOT:   store volatile ptr %h

define void @ret(ptr sret([4 x i64]) %out, ptr %p) {
  call void @slow()
  %v = load i64, ptr %p, align 8
  store i64 %v, ptr %out, align 8
  ret void
}
; CHECK-LABEL: define void @ret(
; CHECK:       store volatile ptr %out, ptr %goc.arganchor
; CHECK-NOT:   store volatile ptr %p

define i64 @afteragg([2 x i64] %agg, ptr %p) {
  call void @slow()
  %v = load i64, ptr %p, align 8
  ret i64 %v
}
; CHECK-LABEL: define i64 @afteragg(
; CHECK:       store volatile ptr %p, ptr %goc.arganchor
