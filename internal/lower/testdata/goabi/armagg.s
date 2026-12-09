// Go 1.24 arm64 ABIInternal -> AAPCS64 entry thunks — generated
	.text
	.globl	val
	.type	val, %function
	.balign	4
val:
	sub	sp, sp, #32
	stp	x29, x30, [sp, #16]
	add	x29, sp, #16
	str	x30, [sp]
	bl	val.impl
	mov	sp, x29
	ldp	x29, x30, [sp], #16
	ret
	.size	val, .-val
	.globl	late
	.type	late, %function
	.balign	4
late:
	sub	sp, sp, #32
	stp	x29, x30, [sp, #16]
	add	x29, sp, #16
	str	x30, [sp]
	sub	sp, sp, #48
	str	x30, [sp]
	str	x7, [sp, #16]
	str	x8, [sp, #24]
	str	x9, [sp, #32]
	bl	late.impl
	mov	sp, x29
	ldp	x29, x30, [sp], #16
	ret
	.size	late, .-late
	.globl	hfa
	.type	hfa, %function
	.balign	4
hfa:
	sub	sp, sp, #32
	stp	x29, x30, [sp, #16]
	add	x29, sp, #16
	str	x30, [sp]
	bl	hfa.impl
	mov	sp, x29
	ldp	x29, x30, [sp], #16
	ret
	.size	hfa, .-hfa
