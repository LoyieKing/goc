; goc-llc on arm64: the stack check reads g.stackguard0 from x28, every
; calling frame keeps its LR copy at 0(SP) (where Go's unwinder looks), and
; a frame address kept in a callee-saved register across a call is moved by
; however far the stack was copied: old SP is saved at 8(SP) before the call;
; afterwards, only if the stack moved (delta != 0, out of line), every callee-saved
; register the function saves gets the delta added when it lies in
; [old SP, old g.stack.hi). Callee-saved registers it does not use hold the
; caller's values and are left to the caller.
; RUN: %goc-llc -O2 -relocation-model=static -mtriple=aarch64-unknown-linux-gnu \
; RUN:   -mattr=+reserve-x28 -frame-pointer=all -disable-tail-calls \
; RUN:   -function-sections -goc-profile=goabi1-arm64 -goc-tables %t.tables.s %s -o - \
; RUN:   | FileCheck %s
; RUN: FileCheck --check-prefix=TABLES %s < %t.tables.s

target triple = "aarch64-unknown-linux-gnu"

declare void @fill(ptr)

define i32 @use_after() {
entry:
  %buf = alloca [4 x i32], align 16
  call void @fill(ptr %buf)
  %p1 = getelementptr inbounds i8, ptr %buf, i64 4
  call void @fill(ptr %p1)
  %a = load i32, ptr %buf, align 16
  ret i32 %a
}

; CHECK-LABEL: use_after:
; CHECK:       ldr x16, [x28, #16]
; CHECK-NEXT:  cmp sp, x16
; CHECK-NEXT:  b.ls
; CHECK:       stp x29, x30, [sp, #[[FP:[0-9]+]]]
; CHECK:       str x30, [sp]
; CHECK:       mov [[OLD:x[0-9]+]], sp
; CHECK-NEXT:  str [[OLD]], [sp, #8]
; CHECK-NEXT:  .Lgoc_call0:
; CHECK-NEXT:  bl fill
; CHECK-NEXT:  .Lgoc_ret0:
; CHECK-NEXT:  ldr [[OSP:x[0-9]+]], [sp, #8]
; CHECK-NEXT:  mov [[D:x[0-9]+]], sp
; CHECK-NEXT:  subs [[D]], [[D]], [[OSP]]
; The repair is out of line: the hot path falls through to the rest of the
; block, the repair sits after the body (before the morestack stub, so the
; pcsp table still gives it the frame size) and branches back.
; CHECK-NEXT:  b.ne [[FIX:\.LBB[0-9_]+]]
; CHECK-NEXT:  [[CONT:\.LBB[0-9_]+]]:
; CHECK:       bl fill
; CHECK:       add sp, sp, #{{[0-9]+}}
; CHECK-NEXT:  ret
; CHECK-NEXT:  [[FIX]]:
; CHECK-NEXT:  ldr [[HI:x[0-9]+]], [x28, #8]
; CHECK-NEXT:  sub [[HI]], [[HI]], [[D]]
; CHECK-NEXT:  add {{x[0-9]+}}, x19, [[D]]
; CHECK-NEXT:  cmp x19, [[OSP]]
; CHECK-NEXT:  ccmp x19, [[HI]], #2, hs
; CHECK-NEXT:  csel x19, {{x[0-9]+}}, x19, lo
; CHECK-NOT:   x20
; CHECK:       b [[CONT]]
; CHECK:       b .LBB
; CHECK-NEXT:  .LBB{{[0-9_]+}}:
; CHECK-NEXT:  .Lgoc_stub0:

; TABLES: .asciz "goabi1-arm64"
