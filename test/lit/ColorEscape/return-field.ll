; A pointer read from a field of a struct in a local is not the address of
; that local: x86-64 returns struct { T *p; } as a plain ptr loaded from its
; first field. The address of a local that went through a pointer slot is.
; RUN: %goc-color-escape %s -o /dev/null -default-ptr-color=cptr 2>&1 | FileCheck %s
; RUN: sed 's/^;BAD //' %s > %t.bad.ll
; RUN: not %goc-color-escape %t.bad.ll -o /dev/null -default-ptr-color=cptr 2>&1 | FileCheck --check-prefix=BAD %s

target triple = "x86_64-unknown-linux-gnu"

%one = type { ptr }
%big = type { i64, i64, ptr }

define ptr @field(ptr byval(%big) align 8 %v) {
  %r = alloca %one, align 8
  %f = getelementptr inbounds %big, ptr %v, i32 0, i32 2
  %p = load ptr, ptr %f, align 8
  store ptr %p, ptr %r, align 8
  %x = load ptr, ptr %r, align 8
  ret ptr %x
}

;BAD define ptr @slot() {
;BAD   %l = alloca i32, align 4
;BAD   %s = alloca ptr, align 8
;BAD   store i32 1, ptr %l, align 4
;BAD   store ptr %l, ptr %s, align 8
;BAD   %x = load ptr, ptr %s, align 8
;BAD   ret ptr %x
;BAD }

; CHECK-NOT: error:
; CHECK: summary: 0 error(s)
; BAD-NOT: in function 'field'
; BAD: error:{{.*}}returned
; BAD: summary: 1 error(s)
