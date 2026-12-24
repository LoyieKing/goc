; A stack address used behind a join of paths with calls is read from its root
; slot at the use, once per block, and not after each call and joined with
; PHIs, which would hold a register all the way. In a loop without a call it
; is read once before the loop.
; RUN: %opt-goc -passes=goc-stackmap -S %s -o - | FileCheck %s
; RUN: %opt-goc -passes=goc-stackmap,goc-reanchor -S %s -o - | FileCheck %s --check-prefix=MAPS

target triple = "x86_64-unknown-linux-gnu"

declare ptr @pick(ptr)
declare void @g()
declare void @h(ptr)

; CHECK-LABEL: define i64 @join(
; CHECK:       a:
; CHECK-NOT:   load volatile
; CHECK:       j:
; CHECK-NEXT:  add i64
; CHECK-NEXT:  [[R:%goc.spill.reload.*]] = load volatile ptr, ptr %goc.spill.root
; CHECK-NEXT:  %v = load i64, ptr [[R]]
; CHECK-NEXT:  store i64 %w, ptr [[R]]
; CHECK-NEXT:  ret i64 %v
define i64 @join(i1 %k, i64 %n) {
entry:
  %buf = alloca [4 x i64], align 16
  %p = call ptr @pick(ptr %buf)
  br i1 %k, label %a, label %b
a:
  call void @g()
  br label %j
b:
  call void @g()
  br label %j
j:
  %w = add i64 %n, 1
  %v = load i64, ptr %p, align 8
  store i64 %w, ptr %p, align 8
  ret i64 %v
}

; CHECK-LABEL: define i64 @loop(
; CHECK:       ph:
; CHECK-NEXT:  [[R:%goc.spill.reload.*]] = load volatile ptr, ptr %goc.spill.root
; CHECK-NEXT:  br label %l
; CHECK:       l:
; CHECK-NOT:   load volatile
; CHECK:       load i64, ptr [[R]]
; CHECK:       ret i64
define i64 @loop(i1 %k, i64 %n) {
entry:
  %buf = alloca [4 x i64], align 16
  %p = call ptr @pick(ptr %buf)
  br i1 %k, label %a, label %b
a:
  call void @g()
  br label %ph
b:
  call void @g()
  br label %ph
ph:
  br label %l
l:
  %i = phi i64 [ 0, %ph ], [ %i1, %l ]
  %v = load i64, ptr %p, align 8
  %i1 = add i64 %i, %v
  %c = icmp ult i64 %i1, %n
  br i1 %c, label %l, label %e
e:
  ret i64 %i1
}

; An operand of a PHI is read at the end of the block it comes from.
; CHECK-LABEL: define ptr @phi(
; CHECK:       a:
; CHECK:       call void @g()
; CHECK-NEXT:  [[R:%goc.spill.reload.*]] = load volatile ptr, ptr %goc.spill.root
; CHECK-NEXT:  br label %j
; CHECK:       phi ptr [ [[R]], %a ], [ null, %entry ]
define ptr @phi(i1 %k) {
entry:
  %buf = alloca [4 x i64], align 16
  %p = call ptr @pick(ptr %buf)
  br i1 %k, label %a, label %j
a:
  call void @g()
  br label %j
j:
  %q = phi ptr [ %p, %a ], [ null, %entry ]
  %v = icmp eq ptr %q, null
  %r = select i1 %v, ptr null, ptr null
  ret ptr %r
}

; An argument of a call is read before the call's stack map, so that the map
; stays next to the call and goc-reanchor adds %x's anchor to that one.
; MAPS-LABEL: define void @arg(
; MAPS:       j:
; MAPS:       load volatile ptr, ptr %goc.arganchor
; MAPS-NEXT:  call {{.*}}@llvm.experimental.stackmap(
; MAPS-NEXT:  call void @h(
; MAPS-NOT:   stackmap
; MAPS:       ret void
define void @arg(i1 %k, ptr %x) {
entry:
  %buf = alloca [4 x i64], align 16
  %p = call ptr @pick(ptr %buf)
  br i1 %k, label %a, label %j
a:
  call void @g()
  br label %j
j:
  call void @h(ptr %x)
  %v = load i64, ptr %p, align 8
  store i64 %v, ptr %x, align 8
  ret void
}

; A constant offset from a root is no root: it is added again to the root.
; CHECK-LABEL: define i64 @fields(
; CHECK:       %p = call ptr @pick(ptr %buf)
; CHECK-NEXT:  store volatile ptr %p, ptr [[ROOT:%goc.spill.root[^,]*]]
; CHECK-NOT:   store volatile
; CHECK:       call void @g()
; CHECK-NEXT:  [[R:%goc.spill.reload.*]] = load volatile ptr, ptr [[ROOT]]
; CHECK-DAG:   [[A:%.*]] = getelementptr i8, ptr [[R]], i64 8
; CHECK-DAG:   [[B:%.*]] = getelementptr i8, ptr [[R]], i64 24
; CHECK-DAG:   load i64, ptr [[A]]
; CHECK-DAG:   store i64 1, ptr [[B]]
; CHECK:       ret i64
define i64 @fields() {
entry:
  %buf = alloca [4 x i64], align 16
  %p = call ptr @pick(ptr %buf)
  %a = getelementptr inbounds i8, ptr %p, i64 8
  %b = getelementptr inbounds i8, ptr %a, i64 16
  store i64 2, ptr %a, align 8
  store i64 2, ptr %b, align 8
  call void @g()
  %v = load i64, ptr %a, align 8
  store i64 1, ptr %b, align 8
  ret i64 %v
}
