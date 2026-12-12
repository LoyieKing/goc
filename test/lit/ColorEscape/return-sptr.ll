; Returning a frame address is an error: the shadow frame ends at return.
; RUN: not %goc-color-escape %s -o /dev/null -default-ptr-color=cptr 2>&1 | FileCheck %s

target triple = "x86_64-unknown-linux-gnu"

define ptr @bad_ret() {
entry:
  %local = alloca i32, align 4
  store i32 3, ptr %local, align 4
  ret ptr %local
}

; CHECK: error: address of local 'local' is returned: its frame ends when the function returns
; CHECK: summary: 1 error(s)
