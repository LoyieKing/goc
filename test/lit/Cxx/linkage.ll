; goc-cxx: comdats, sections and personalities go, weak linkage stays; an
; alias of a function (also of another alias) becomes a function that calls
; it, with the attributes that are part of the calling convention.
; RUN: %opt-goc -passes=goc-cxx -S %s -o - | FileCheck %s

%T = type { i64, i64, i64 }

; CHECK-NOT: comdat
; CHECK-NOT: section
; CHECK-NOT: personality
$f = comdat any
$v = comdat any
@v = linkonce_odr global i32 1, section "here", comdat, align 4
@tab = global ptr @alias2

; CHECK: @v = linkonce_odr global i32 1, align 4
; CHECK: @tab = global ptr @alias2

@alias = weak_odr alias void (ptr, i8), ptr @f
@alias2 = alias void (ptr, i8), ptr @alias

declare i32 @__gxx_personality_v0(...)

; CHECK: define linkonce_odr void @f(ptr sret(%T) align 8 %r, i8 signext %x) align 2 {
define linkonce_odr void @f(ptr sret(%T) align 8 %r, i8 signext %x) section "there" comdat align 2 personality ptr @__gxx_personality_v0 {
  ret void
}

; CHECK: define weak_odr void @alias(ptr sret(%T) align 8 %0, i8 signext %1)
; CHECK-NEXT: call void @f(ptr sret(%T) align 8 %0, i8 signext %1)
; CHECK-NEXT: ret void
; CHECK: define void @alias2(ptr sret(%T) align 8 %0, i8 signext %1)
; CHECK-NEXT: call void @{{f|alias}}(ptr sret(%T) align 8 %0, i8 signext %1)
