; An amd64 Go stack is 8-byte aligned. The expansion of memcpy must not raise
; the alignment of a local: a load from it would be folded into an instruction
; that needs a 16-byte aligned operand. (goc rewrites movaps itself later.)
; RUN: %goc-llc -mtriple=x86_64-unknown-linux-gnu -O2 %s -o - | FileCheck %s

; CHECK-LABEL: f:
; CHECK-NOT: xorps {{.*}}(%r{{[sb]}}p)
; CHECK: retq
define void @f(ptr %p, ptr %q, i1 %c) "no-realign-stack" "tune-cpu"="generic" {
  %a = alloca [48 x i8], align 16
  call void @llvm.memcpy.p0.p0.i64(ptr align 16 %a, ptr align 1 %q, i64 48, i1 false)
  call void asm sideeffect "", "*m,~{memory}"(ptr elementtype([48 x i8]) %a)
  br i1 %c, label %then, label %done
then:
  %x = load <16 x i8>, ptr %p, align 1
  %y = load <16 x i8>, ptr %a, align 8
  %z = xor <16 x i8> %x, %y
  store <16 x i8> %z, ptr %p, align 1
  br label %done
done:
  ret void
}

declare void @llvm.memcpy.p0.p0.i64(ptr, ptr, i64, i1)

!llvm.module.flags = !{!0}
!0 = !{i32 1, !"override-stack-alignment", i32 8}
