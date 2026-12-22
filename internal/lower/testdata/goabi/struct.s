# Go 1.24 ABIInternal -> SysV entry thunks — generated
	.text
	.globl	mk
	.type	mk,@function
mk:
	pushq	%rbp
	movq	%rsp, %rbp
	subq	$16, %rsp
	movss	%xmm0, 0(%rsp)
	movl	%eax, 4(%rsp)
	movq	%rbx, %rsi
	movq	0(%rsp), %rdi
	movsbl	%sil, %esi
	call	mk.impl
	movq	%rax, 8(%rsp)
	movss	8(%rsp), %xmm0
	movl	12(%rsp), %eax
	pxor	%xmm15, %xmm15
	movq	%rbp, %rsp
	popq	%rbp
	ret
	.size	mk, .-mk
	.globl	sum
	.type	sum,@function
sum:
	pushq	%rbp
	movq	%rsp, %rbp
	subq	$64, %rsp
	movss	%xmm0, 24(%rsp)
	movl	%eax, 28(%rsp)
	movq	%rbx, 0(%rsp)
	movq	%rcx, 8(%rsp)
	movw	%di, 16(%rsp)
	movq	$0, 40(%rsp)
	movq	%rsi, %rdx
	movq	24(%rsp), %rsi
	leaq	32(%rsp), %rdi
	call	sum.impl
	movq	32(%rsp), %rax
	movq	40(%rsp), %rbx
	movzwl	48(%rsp), %ecx
	pxor	%xmm15, %xmm15
	movq	%rbp, %rsp
	popq	%rbp
	ret
	.size	sum, .-sum
