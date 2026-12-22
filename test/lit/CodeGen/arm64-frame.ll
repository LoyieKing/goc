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
; The second call has nothing to repair: the save slots are not its business.
; CHECK:       b [[CONT]]
; CHECK-NEXT:  .LBB{{[0-9_]+}}:
; CHECK-NEXT:  .Lgoc_stub0:

; A pointer argument in x0-x7 has no arganchor slot on arm64 (goc-reanchor):
; it may point into the caller's frame, so the frame fix treats x0 as a frame
; address from entry. Here eleven values are live across the calls and p is
; spilled (paired with another value) to [sp, #72]; both repair blocks
; rebase that slot.
declare i64 @grow(i64)
declare i64 @sink11(i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64)

define i64 @press(ptr %p, i64 %a, i64 %b, i64 %c, i64 %d, i64 %e, i64 %f) {
entry:
  %g = mul i64 %a, %b
  %h = mul i64 %c, %d
  %i = mul i64 %e, %f
  %j = add i64 %a, %f
  %k = add i64 %b, %e
  %r0 = call i64 @grow(i64 %a)
  %s = call i64 @sink11(i64 %a, i64 %b, i64 %c, i64 %d, i64 %e, i64 %f, i64 %g, i64 %h, i64 %i, i64 %j, i64 %k)
  %r = add i64 %r0, %s
  %q = getelementptr inbounds i64, ptr %p, i64 2
  store i64 %r, ptr %q, align 8
  %t1 = add i64 %r, %a
  %t2 = add i64 %t1, %b
  %t3 = add i64 %t2, %c
  %t4 = add i64 %t3, %d
  %t5 = add i64 %t4, %e
  %t6 = add i64 %t5, %f
  %t7 = add i64 %t6, %g
  %t8 = add i64 %t7, %h
  %t9 = add i64 %t8, %i
  %t10 = add i64 %t9, %j
  %t11 = add i64 %t10, %k
  ret i64 %t11
}

; CHECK-LABEL: press:
; CHECK:       stp x0, {{x[0-9]+}}, [sp, #72]
; CHECK:       add x29, sp, #160
; CHECK:       bl grow
; CHECK:       b.ne [[FIX1:\.LBB[0-9_]+]]
; CHECK:       bl sink11
; CHECK:       b.ne [[FIX2:\.LBB[0-9_]+]]
; CHECK:       ldp [[P:x[0-9]+]], {{x[0-9]+}}, [sp, #72]
; CHECK:       str {{x[0-9]+}}, [[[P]], #16]
; CHECK:       [[FIX1]]:
; CHECK:       ldr x11, [sp, #72]
; CHECK-NEXT:  add x10, x11, x16
; CHECK-NEXT:  cmp x11, x9
; CHECK-NEXT:  ccmp x11, x17, #2, hs
; CHECK-NEXT:  csel x11, x10, x11, lo
; CHECK-NEXT:  str x11, [sp, #72]
; CHECK:       [[FIX2]]:
; CHECK:       ldr x11, [sp, #72]
; CHECK:       str x11, [sp, #72]
; CHECK:       .Lgoc_stub1:

; A leaf has a frame too (-frame-pointer=all) and keeps the same LR copy
; at 0(SP), below its frame record: a nil dereference in it is unwound by
; Go's sigpanic, which reads the return address there.
define i64 @leaf(ptr %p) {
entry:
  %v = load i64, ptr %p, align 8
  %r = add i64 %v, 1
  ret i64 %r
}

; CHECK-LABEL: leaf:
; CHECK:       sub sp, sp, #32
; CHECK-NEXT:  stp x29, x30, [sp, #16]
; CHECK-NEXT:  add x29, sp, #16
; CHECK:       str x30, [sp]
; CHECK-NEXT:  ldr {{x[0-9]+}}, [x0]

define i64 @leaf_locals(ptr %p, i64 %n) {
entry:
  %buf = alloca [16 x i64], align 8
  %e = getelementptr inbounds [16 x i64], ptr %buf, i64 0, i64 3
  store volatile i64 %n, ptr %e, align 8
  %i = and i64 %n, 15
  %f = getelementptr inbounds [16 x i64], ptr %buf, i64 0, i64 %i
  %a = load volatile i64, ptr %f, align 8
  %v = load i64, ptr %p, align 8
  %r = add i64 %v, %a
  ret i64 %r
}

; CHECK-LABEL: leaf_locals:
; CHECK:       stp x29, x30, [sp, #[[REC:[0-9]+]]]
; CHECK:       str x30, [sp]
; CHECK:       str x1, [sp, #40]

; TABLES: .asciz "goabi1-arm64"
