; An intrinsic the backend turns into instructions is no safepoint: a stack
; address live across it stays in its SSA value, with no stack map and no
; root slot (llvm-libc's multiword arithmetic carries one through
; uadd.with.overflow). An operation too wide for the target's registers may
; become a library call, so it stays a safepoint.
; RUN: %opt-goc -passes=goc-stackmap -S %s -o - | FileCheck %s

target triple = "x86_64-unknown-linux-gnu"

declare {i64, i1} @llvm.uadd.with.overflow.i64(i64, i64)
declare i64 @llvm.ctlz.i64(i64, i1)
declare {i128, i1} @llvm.umul.with.overflow.i128(i128, i128)
declare ptr @pick(ptr)

; CHECK-LABEL: define i64 @carry(
; CHECK-NOT:   goc.spill.root
; CHECK:       %p = call ptr @pick(ptr %buf)
; CHECK-NOT:   stackmap
; CHECK:       store i64 %z, ptr %p
; CHECK:       ret i64
define i64 @carry(i64 %a, i64 %b) {
entry:
  %buf = alloca [4 x i64], align 16
  %p = call ptr @pick(ptr %buf)
  %s = call {i64, i1} @llvm.uadd.with.overflow.i64(i64 %a, i64 %b)
  %v = extractvalue {i64, i1} %s, 0
  %z = call i64 @llvm.ctlz.i64(i64 %v, i1 true)
  store i64 %z, ptr %p, align 8
  ret i64 %v
}

; CHECK-LABEL: define i64 @wide(
; CHECK:       store volatile ptr %p, ptr %goc.spill.root
; CHECK:       call void (i64, i32, ...) @llvm.experimental.stackmap(
; CHECK-NEXT:  call { i128, i1 } @llvm.umul.with.overflow.i128(
; CHECK:       [[R:%goc.spill.reload.*]] = load volatile ptr, ptr %goc.spill.root
; CHECK:       store i64 %t, ptr [[R]]
; CHECK:       ret i64
define i64 @wide(i128 %a) {
entry:
  %buf = alloca [4 x i64], align 16
  %p = call ptr @pick(ptr %buf)
  %m = call {i128, i1} @llvm.umul.with.overflow.i128(i128 %a, i128 3)
  %v = extractvalue {i128, i1} %m, 0
  %t = trunc i128 %v to i64
  store i64 %t, ptr %p, align 8
  ret i64 %t
}
