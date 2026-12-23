; goc-cxx: llvm.global_ctors becomes one external function per priority, in
; the order of the list; its name sorts by priority. The destructors go.
; RUN: %opt-goc -passes=goc-cxx -goc-tu=dir/x.cc -S %s -o - | FileCheck %s

; CHECK-NOT: llvm.global_ctors
; CHECK-NOT: llvm.global_dtors
@llvm.global_ctors = appending global [4 x { i32, ptr, ptr }] [
  { i32, ptr, ptr } { i32 65535, ptr @a, ptr null },
  { i32, ptr, ptr } { i32 200, ptr @b, ptr null },
  { i32, ptr, ptr } { i32 65535, ptr null, ptr null },
  { i32, ptr, ptr } { i32 65535, ptr @c, ptr null }]
@llvm.global_dtors = appending global [1 x { i32, ptr, ptr }] [{ i32, ptr, ptr } { i32 65535, ptr @d, ptr null }]

define internal void @a() {
  ret void
}
define internal void @b() {
  ret void
}
define internal void @c() {
  ret void
}
define internal void @d() {
  ret void
}

; CHECK: define dso_local void @__goc_ctor_00200_dir_x_cc()
; CHECK-NEXT: call void @b()
; CHECK-NEXT: ret void
; CHECK: define dso_local void @__goc_ctor_65535_dir_x_cc()
; CHECK-NEXT: call void @a()
; CHECK-NEXT: call void @c()
; CHECK-NEXT: ret void
