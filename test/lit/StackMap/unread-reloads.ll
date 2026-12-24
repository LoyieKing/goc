; Of the calls between two uses of a stack address only the last one is
; followed by a reload: the others would be volatile loads nobody reads, which
; the backend has to keep. The address stays a root at every call.
; RUN: %opt-goc -passes=goc-stackmap -S %s -o - | FileCheck %s

target triple = "x86_64-unknown-linux-gnu"

declare ptr @pick(ptr)
declare void @g()

; CHECK-LABEL: define i64 @run(
; CHECK:       store volatile ptr %p, ptr [[ROOT:%goc.spill.root[^,]*]]
; CHECK:       @llvm.experimental.stackmap({{.*}}ptr [[ROOT]])
; CHECK-NEXT:  call void @g()
; CHECK-NEXT:  call {{.*}}@llvm.experimental.stackmap({{.*}}ptr [[ROOT]])
; CHECK-NEXT:  call void @g()
; CHECK-NEXT:  call {{.*}}@llvm.experimental.stackmap({{.*}}ptr [[ROOT]])
; CHECK-NEXT:  call void @g()
; CHECK-NEXT:  [[R:%goc.spill.reload.*]] = load volatile ptr, ptr [[ROOT]]
; CHECK-NEXT:  load i64, ptr [[R]]
define i64 @run() {
entry:
  %buf = alloca [4 x i64], align 16
  %p = call ptr @pick(ptr %buf)
  call void @g()
  call void @g()
  call void @g()
  %v = load i64, ptr %p, align 8
  ret i64 %v
}

; A use on one of two paths, with a call on each: only that path reads it.
; CHECK-LABEL: define i64 @paths(
; CHECK:       b:
; CHECK:       call void @g()
; CHECK-NEXT:  load volatile ptr, ptr %goc.spill.root
; CHECK:       c:
; CHECK-NOT:   load volatile
; CHECK:       ret i64 0
define i64 @paths(i1 %k) {
entry:
  %buf = alloca [4 x i64], align 16
  %p = call ptr @pick(ptr %buf)
  call void @g()
  br i1 %k, label %b, label %c
b:
  call void @g()
  %v = load i64, ptr %p, align 8
  ret i64 %v
c:
  call void @g()
  ret i64 0
}
