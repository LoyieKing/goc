; A phi may name a thread_local once per edge, several times for one block.
; RUN: %opt-goc -passes=goc-cxx -S %s | FileCheck %s
target triple = "x86_64-unknown-linux-gnu"

@x = thread_local global i64 0
@y = global i64 0

; CHECK-LABEL: define ptr @f
; CHECK: entry:
; CHECK-NEXT: [[A:%.*]] = call{{.*}} ptr @__goc_tls_get(ptr @__goc_tlsv_x)
; CHECK-NEXT: switch
; CHECK: other:
; CHECK-NEXT: [[B:%.*]] = call{{.*}} ptr @__goc_tls_get(ptr @__goc_tlsv_x)
; CHECK-NEXT: br label %join
; CHECK: phi ptr [ [[A]], %entry ], [ [[A]], %entry ], [ [[B]], %other ]
; CHECK: call{{.*}} ptr @__goc_tls_get(ptr @__goc_tlsv_x)
; CHECK-NEXT: store i64 1
define ptr @f(i32 %c) {
entry:
  switch i32 %c, label %other [ i32 1, label %join
                                i32 2, label %join ]
other:
  br label %join
join:
  %p = phi ptr [ @x, %entry ], [ @x, %entry ], [ @x, %other ]
  store i64 1, ptr @x
  ret ptr %p
}
