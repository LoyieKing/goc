; goc-frameaddr-fix on amd64: a frame address minus an unknown integer
; ("tainted": the lattice cannot tell an address from an offset) live in a
; callee-saved register across a call. When the stack moved (RBP differs
; from goc.oldfp), the cold block adds delta and keeps the result only if it
; lies in the new g.stack [lo, hi): the old value lay in the old stack. An
; offset (p - q) is a small integer and never in range.
; RUN: %goc-llc -O2 -relocation-model=pic -march=x86-64 -frame-pointer=all \
; RUN:   -disable-tail-calls -goc-frameaddr-stats %s -o - 2>%t.err | FileCheck %s
; RUN: FileCheck --check-prefix=STATS %s < %t.err

target triple = "x86_64-unknown-linux-gnu"

declare void @fill(ptr)
declare void @grow()

define i64 @sub_live(i64 %x, i64 %y) {
entry:
  %goc.oldfp = alloca i64, align 8, !goc.root !0
  %buf = alloca [8 x i64], align 16
  call void @fill(ptr %buf)
  %pi = ptrtoint ptr %buf to i64
  %t = sub i64 %pi, %x
  call void @grow()
  %u = add i64 %t, %y
  %p = inttoptr i64 %u to ptr
  store i64 7, ptr %p, align 8
  %v = load i64, ptr %buf, align 16
  ret i64 %v
}

!0 = !{!"oldfp"}

; CHECK-LABEL: sub_live:
; CHECK:       callq fill@PLT
; CHECK-NEXT:  leaq -96(%rbp), [[T:%r[0-9a-z]+]]
; CHECK-NEXT:  subq %{{[a-z0-9]+}}, [[T]]
; CHECK-NEXT:  movq %rbp, -104(%rbp)
; CHECK-NEXT:  callq grow@PLT
; CHECK-NEXT:  cmpq %rbp, -104(%rbp)
; CHECK-NEXT:  jne [[FIX:\.LBB[0-9_]+]]
; CHECK:       retq
; CHECK:       [[FIX]]:
; CHECK-NEXT:  movq %rbp, [[D:%r[0-9a-z]+]]
; CHECK-NEXT:  subq -104(%rbp), [[D]]
; CHECK-NEXT:  movq %fs:-8, [[SZ:%r[0-9a-z]+]]
; CHECK-NEXT:  movq ([[SZ]]), [[LO:%r[0-9a-z]+]]
; CHECK-NEXT:  movq 8([[SZ]]), [[SZ]]
; CHECK-NEXT:  subq [[LO]], [[SZ]]
; CHECK-NEXT:  leaq ([[T]],[[D]]), [[W:%r[0-9a-z]+]]
; CHECK-NEXT:  movq [[W]], [[R:%r[0-9a-z]+]]
; CHECK-NEXT:  subq [[LO]], [[R]]
; CHECK-NEXT:  cmpq [[SZ]], [[R]]
; CHECK-NEXT:  cmovbq [[W]], [[T]]

; STATS: goc-frameaddr-fix: sub_live calls=2 {{.*}} taint=1 {{.*}} unrepairable=0
