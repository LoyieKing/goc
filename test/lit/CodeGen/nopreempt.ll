; "goc-nopreempt" (the write-barrier helpers of CEGptr.cpp): the tables mark
; the whole function an unsafe point, so the runtime never preempts it
; asynchronously between the barrier and the write. An ordinary function's
; body stays a safe point; one with no stack check gets a one-entry table.
; RUN: %goc-llc -O2 -relocation-model=pic -march=x86-64 -frame-pointer=all \
; RUN:   -disable-tail-calls -function-sections -goc-tables %t.tables.s %s -o /dev/null
; RUN: FileCheck %s < %t.tables.s

target triple = "x86_64-unknown-linux-gnu"

declare void @ext(ptr)

define void @plain(ptr %p) {
  call void @ext(ptr %p)
  ret void
}

define void @nopre(ptr %p) "goc-nopreempt" {
  call void @ext(ptr %p)
  ret void
}

define void @leaf(ptr %p, ptr %v) "goc-nopreempt" {
  store ptr %v, ptr %p, align 8
  ret void
}

; CHECK-LABEL: .section .goc.pcvalue
; CHECK:      {{^}}	.byte 4{{$}}
; CHECK-NEXT: .uleb128 3
; CHECK-NEXT: .uleb128 0
; CHECK-NEXT: .sleb128 -2
; CHECK-NEXT: .uleb128 .Lgoc_body{{[0-9]+}}-plain
; CHECK-NEXT: .sleb128 -1
; CHECK:      {{^}}	.byte 4{{$}}
; CHECK-NEXT: .uleb128 3
; CHECK-NEXT: .uleb128 0
; CHECK-NEXT: .sleb128 -2
; CHECK-NEXT: .uleb128 .Lgoc_body{{[0-9]+}}-nopre
; CHECK-NEXT: .sleb128 -2
; CHECK-NEXT: .uleb128 .Lgoc_stub{{[0-9]+}}-nopre
; CHECK-NEXT: .sleb128 -2
; CHECK:      {{^}}	.byte 4{{$}}
; CHECK-NEXT: .uleb128 1
; CHECK-NEXT: .uleb128 0
; CHECK-NEXT: .sleb128 -2
