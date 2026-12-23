; goc-cxx: the conventions that preserve registers become the C convention, in
; functions and calls alike (V8 has them on slow paths); others are errors.
; RUN: %opt-goc -passes=goc-cxx -S %s | FileCheck %s
; RUN: sed 's/preserve_allcc/win64cc/' %s | not %opt-goc -passes=goc-cxx -S - 2>&1 | FileCheck --check-prefix=BAD %s

; CHECK-NOT: cc void @grow
; CHECK: define void @all(
; CHECK: define fastcc void @part(
; CHECK: call void @grow(ptr %p)
; CHECK: call void @all(ptr %p)
; CHECK: call void %f(ptr %p)
; BAD: error: all has or calls a function of calling convention 79, which goc does not support
declare preserve_mostcc void @grow(ptr)
define preserve_allcc void @all(ptr %p) {
  ret void
}
define fastcc void @part(ptr %p) {
  ret void
}
define void @user(ptr %p, ptr %f) {
  call preserve_mostcc void @grow(ptr %p)
  call preserve_allcc void @all(ptr %p)
  call preserve_mostcc void %f(ptr %p)
  ret void
}
