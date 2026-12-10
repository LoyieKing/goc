; goc-llc on arm64 at -O0: the fast register allocator materializes the page
; of @g once, spills it, and reloads it before each later user. GocA64AdrpPair
; gives every low-12 user its own ADRP, so the reloads are never read as a
; page; the original ADRP is still read (by the spill) and must not be left
; unpaired: Go has no relocation for a lone ADRP. It gets an `add :lo12:`
; (Go's R_ADDRARM64 pair) and the spilled value becomes the full address.
; RUN: %goc-llc -O0 -relocation-model=static -mtriple=aarch64-unknown-linux-gnu \
; RUN:   -mattr=+reserve-x28 -frame-pointer=all -disable-tail-calls \
; RUN:   -function-sections -goc-profile=goabi1-arm64 -goc-tables %t.tables.s %s -o - \
; RUN:   | FileCheck %s

target triple = "aarch64-unknown-linux-gnu"

@g = dso_local global ptr null, align 8

declare void @f()

define void @spilled_page(ptr %p) {
entry:
  store ptr %p, ptr @g, align 8
  call void @f()
  %v = load ptr, ptr @g, align 8
  store i64 1, ptr %v, align 8
  store ptr null, ptr @g, align 8
  ret void
}

; CHECK-LABEL: spilled_page:
; CHECK:       adrp [[R:x[0-9]+]], g
; CHECK-NEXT:  add [[R]], [[R]], :lo12:g
; CHECK-NEXT:  stur [[R]], [x29, #-8]
; CHECK-NEXT:  adrp [[S:x[0-9]+]], g
; CHECK-NEXT:  str x0, [[[S]], :lo12:g]
; CHECK:       bl f
; CHECK:       ldur [[T:x[0-9]+]], [x29, #-8]
; CHECK-NEXT:  adrp [[T]], g
; CHECK-NEXT:  ldr {{x[0-9]+}}, [[[T]], :lo12:g]
; CHECK:       adrp [[U:x[0-9]+]], g
; CHECK-NEXT:  str xzr, [[[U]], :lo12:g]
; CHECK-NOT:   adrp
; CHECK:       ret
