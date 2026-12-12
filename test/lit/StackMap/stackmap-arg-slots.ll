; -O0 (the backend's goc-stackmap run with -goc-arg-slots): clang uses an
; sret pointer directly instead of storing it into an alloca, and goc-reanchor
; does not run. goc-stackmap gives it an entry slot in the frame map; every
; use, the memcpy into the buffer too, reloads it, so a write after a call
; that moved the stack lands in the new frame. A parameter clang already
; keeps in its own alloca is left as it is. Without the flag (the -O2 run,
; where goc-reanchor anchors it) nothing changes.
; RUN: %opt-goc -passes=goc-stackmap -goc-arg-slots -S %s -o - | FileCheck %s
; RUN: %opt-goc -passes=goc-stackmap -S %s -o - | FileCheck --check-prefix=NOFLAG %s

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

%struct.trip = type { i64, i64, i64 }

declare i64 @deep(i64)
declare void @llvm.memcpy.p0.p0.i64(ptr, ptr, i64, i1)

define void @mk(ptr sret(%struct.trip) %0, ptr %1, i64 %2) {
  %p.addr = alloca ptr, align 8
  %t = alloca %struct.trip, align 8
  store ptr %1, ptr %p.addr, align 8
  %a = getelementptr inbounds %struct.trip, ptr %0, i32 0, i32 0
  store i64 %2, ptr %a, align 8
  %r = call i64 @deep(i64 %2)
  %b = getelementptr inbounds %struct.trip, ptr %0, i32 0, i32 1
  store i64 %r, ptr %b, align 8
  ; goc-stackmap makes a small copy llvm.memcpy.inline (no libc call)
  call void @llvm.memcpy.p0.p0.i64(ptr %0, ptr %t, i64 8, i1 false)
  ret void
}

; CHECK-LABEL: define void @mk(
; CHECK: %goc.argslot = alloca ptr, align 8{{.*}}!goc.frame.words
; CHECK: store ptr %0, ptr %goc.argslot, align 8, !goc.frame.words
; CHECK: store ptr %1, ptr %p.addr
; CHECK: [[A:%goc.arg[0-9]*]] = load ptr, ptr %goc.argslot
; CHECK-NEXT: %a = getelementptr inbounds %struct.trip, ptr [[A]]
; CHECK: call i64 @deep
; CHECK-NEXT: [[B:%goc.arg[0-9]*]] = load ptr, ptr %goc.argslot
; CHECK-NEXT: %b = getelementptr inbounds %struct.trip, ptr [[B]]
; CHECK: [[C:%goc.arg[0-9]*]] = load ptr, ptr %goc.argslot
; CHECK: call void @llvm.memcpy.inline.p0.p0.i64(ptr [[C]]
; NOFLAG-NOT: goc.argslot
