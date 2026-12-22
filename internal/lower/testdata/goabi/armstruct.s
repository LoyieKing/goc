// Go 1.24 arm64 ABIInternal -> AAPCS64 entry thunks — generated
	.text
	.globl	mk
	.type	mk, %function
	.balign	4
mk:
	sub	sp, sp, #32
	stp	x29, x30, [sp, #8]
	add	x29, sp, #8
	str	x30, [sp]
	sub	sp, sp, #32
	str	x30, [sp]
	str	s0, [sp, #16]
	str	w0, [sp, #20]
	ldr	x0, [sp, #16]
	bl	mk.impl
	str	x0, [sp, #24]
	ldr	s0, [sp, #24]
	ldr	w0, [sp, #28]
	sub	sp, x29, #8
	ldp	x29, x30, [sp, #8]
	add	sp, sp, #32
	ret
	.size	mk, .-mk
	.globl	sum
	.type	sum, %function
	.balign	4
sum:
	sub	sp, sp, #32
	stp	x29, x30, [sp, #8]
	add	x29, sp, #8
	str	x30, [sp]
	sub	sp, sp, #80
	str	x30, [sp]
	str	s0, [sp, #16]
	str	w0, [sp, #20]
	str	x1, [sp, #24]
	str	x2, [sp, #32]
	strh	w3, [sp, #40]
	str	xzr, [sp, #56]
	mov	x2, x4
	ldr	x0, [sp, #16]
	add	x1, sp, #24
	add	x8, sp, #48
	bl	sum.impl
	ldr	x0, [sp, #48]
	ldr	x1, [sp, #56]
	ldrh	w2, [sp, #64]
	sub	sp, x29, #8
	ldp	x29, x30, [sp, #8]
	add	sp, sp, #32
	ret
	.size	sum, .-sum
