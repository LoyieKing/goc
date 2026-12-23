; goc-cxx: code with exceptions (IR from elsewhere; goc's clang runs with
; -fno-exceptions) is an error in words, not a crash further on.
; RUN: not %opt-goc -passes=goc-cxx -S %s -o /dev/null 2>&1 | FileCheck %s
; CHECK: error: thrower uses C++ exceptions, which goc does not support
; CHECK: error: catcher uses C++ exceptions, which goc does not support

declare void @__cxa_throw(ptr, ptr, ptr)
declare void @g()
declare i32 @__gxx_personality_v0(...)

define void @thrower(ptr %e) {
  call void @__cxa_throw(ptr %e, ptr null, ptr null)
  unreachable
}
define void @catcher() personality ptr @__gxx_personality_v0 {
  invoke void @g() to label %ok unwind label %bad
ok:
  ret void
bad:
  %l = landingpad { ptr, i32 } cleanup
  ret void
}
