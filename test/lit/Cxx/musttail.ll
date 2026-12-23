; goc-cxx: no tail calls (docs/design/cxx.md), in C or C++.
; RUN: %opt-goc -passes=goc-cxx -S %s -o - | FileCheck %s

declare i64 @g(ptr, i64)

; CHECK: %r = call i64 @g(ptr %p, i64 1)
; CHECK-NEXT: ret i64 %r
define i64 @f(ptr %p, i64 %x) {
  %r = musttail call i64 @g(ptr %p, i64 1)
  ret i64 %r
}
