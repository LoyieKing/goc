; A root is saved before the first safepoint on its way, not where it is
; defined, if that is reached less often: a fast path without a call stores
; nothing. The slot must be written before every call whose map names it, and
; before every read of it.
; RUN: %opt-goc -passes=goc-reanchor -S %s -o - | FileCheck %s

target triple = "x86_64-unknown-linux-gnu"

declare void @slow(i32)
declare void @take(ptr)

; CHECK-LABEL: define i64 @fast(
; CHECK-NOT:   store volatile
; CHECK:       cold:
; CHECK-NEXT:  store volatile ptr %p, ptr [[S:%goc.arganchor[0-9]*]]
; CHECK-NEXT:  call {{.*}}stackmap({{.*}}ptr [[S]])
; CHECK-NEXT:  call void @slow(
; CHECK-NEXT:  load volatile ptr, ptr [[S]]
; CHECK:       ret i64
define i64 @fast(ptr %p, i64 %n) {
entry:
  %v = load i64, ptr %p, align 8
  %c = icmp eq i64 %v, %n
  br i1 %c, label %cold, label %out, !prof !0
cold:
  call void @slow(i32 0)
  %w = load i64, ptr %p, align 8
  ret i64 %w
out:
  ret i64 %v
}

; Two calls in a row: one save. The second call is reached behind the first.
; CHECK-LABEL: define i64 @twice(
; CHECK:       cold:
; CHECK-NEXT:  store volatile ptr %p
; CHECK-NOT:   store volatile
; CHECK:       ret i64
define i64 @twice(ptr %p, i1 %c) {
entry:
  br i1 %c, label %cold, label %out, !prof !0
cold:
  call void @slow(i32 0)
  call void @slow(i32 1)
  %w = load i64, ptr %p, align 8
  ret i64 %w
out:
  ret i64 0
}

; The second call is reached behind the first one and past it: %p would be in
; the slot on one way and in a register on the other. Save it on entry.
; CHECK-LABEL: define i64 @mixed(
; CHECK:       entry:
; CHECK:       store volatile ptr %p
; CHECK:       br i1
; CHECK-NOT:   store volatile
; CHECK:       ret i64
define i64 @mixed(ptr %p, i1 %c, i1 %d) {
entry:
  br i1 %c, label %a, label %b, !prof !0
a:
  call void @slow(i32 0)
  br label %b
b:
  br i1 %d, label %e, label %out, !prof !0
e:
  call void @slow(i32 1)
  %w = load i64, ptr %p, align 8
  ret i64 %w
out:
  ret i64 0
}

; A loop saves its pointer in the loop's exit, not once per turn.
; CHECK-LABEL: define i64 @scan(
; CHECK:       loop:
; CHECK-NOT:   store volatile
; CHECK:       done:
; CHECK:       store volatile ptr %q
; CHECK:       call void @slow(
; CHECK:       ret i64
define i64 @scan(ptr %p) {
entry:
  %buf = alloca [32 x i8], align 16
  call void @take(ptr %buf)
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %j, %loop ]
  %q = getelementptr i8, ptr %buf, i64 %i
  %v = load i8, ptr %q, align 1
  %j = add i64 %i, 1
  %c = icmp eq i8 %v, 0
  br i1 %c, label %done, label %loop
done:
  call void @slow(i32 0)
  store i8 1, ptr %q, align 1
  ret i64 %i
}

!0 = !{!"branch_weights", i32 1, i32 1000}
