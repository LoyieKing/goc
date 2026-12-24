; The SP table follows each push and pop: a CPU profile's signal can stop
; between them, and Go finds the caller by this table alone. A label stands
; before each instruction that is at another SP than the one before it, also
; behind an epilogue in the middle of the function.
; RUN: %goc-llc -O2 -relocation-model=pic -march=x86-64 -frame-pointer=all \
; RUN:   -disable-tail-calls -function-sections -goc-tables %t.tables.s %s -o %t.s
; RUN: FileCheck %s < %t.s
; RUN: FileCheck --check-prefix=TABLE %s < %t.tables.s

target triple = "x86_64-unknown-linux-gnu"

declare i64 @ext(i64)

; CHECK-LABEL: twice:
; CHECK:       .Lgoc_body
; CHECK:       pushq %rbp
; CHECK-NOT:   {{^}}	{{[a-z]}}
; CHECK:       .Lgoc_sp{{[0-9]+}}:
; CHECK-NEXT:  movq %rsp, %rbp
; CHECK:       pushq %rbx
; CHECK-NOT:   {{^}}	{{[a-z]}}
; CHECK:       .Lgoc_sp{{[0-9]+}}:
; CHECK:       callq ext
; CHECK:       popq %rbx
; CHECK:       .Lgoc_sp{{[0-9]+}}:
; CHECK-NEXT:  popq %rbp
; CHECK:       .Lgoc_sp{{[0-9]+}}:
; CHECK-NEXT:  retq
; CHECK:       .Lgoc_stub
define i64 @twice(i64 %a) {
  %x = call i64 @ext(i64 %a)
  %y = add i64 %x, %a
  ret i64 %y
}

; Without calls there is no check, and the table begins at the entry's SP.
; CHECK-LABEL: leaf:
; CHECK:       pushq %rbp
; CHECK:       .Lgoc_sp{{[0-9]+}}:
; CHECK-NEXT:  movq %rsp, %rbp
; CHECK:       popq %rbp
; CHECK:       .Lgoc_sp{{[0-9]+}}:
; CHECK-NEXT:  retq
define i64 @leaf(i64 %a) {
  %y = add i64 %a, 1
  ret i64 %y
}

; TABLE-LABEL: .section .goc.pcvalue
; TABLE:      {{^}}	.byte 1{{$}}
; TABLE-NEXT: .uleb128
; TABLE-NEXT: .uleb128 0
; TABLE-NEXT: .sleb128 0
; TABLE-NEXT: .uleb128 .Lgoc_sp{{[0-9]+}}-twice
; TABLE-NEXT: .sleb128 8
; TABLE:      .sleb128 0{{$}}
; TABLE-NEXT: .uleb128 .Lgoc_stub{{[0-9]+}}-twice
; TABLE-NEXT: .sleb128 0
; TABLE:      .uleb128 .Lgoc_sp{{[0-9]+}}-leaf
; TABLE-NEXT: .sleb128 8
; TABLE-NEXT: .uleb128 .Lgoc_sp{{[0-9]+}}-leaf
; TABLE-NEXT: .sleb128 0
