// Go 1.24 arm64 ABIInternal -> AAPCS64 entry thunks — generated
	.text
	.globl	val
	.type	val, %function
	.balign	4
val:
	sub	sp, sp, #32
	stp	x29, x30, [sp, #8]
	add	x29, sp, #8
	str	x30, [sp]
	bl	val.impl
	sub	sp, x29, #8
	ldp	x29, x30, [sp, #8]
	add	sp, sp, #32
	ret
	.size	val, .-val
	.globl	late
	.type	late, %function
	.balign	4
late:
	sub	sp, sp, #32
	stp	x29, x30, [sp, #8]
	add	x29, sp, #8
	str	x30, [sp]
	sub	sp, sp, #48
	str	x30, [sp]
	str	x7, [sp, #16]
	str	x8, [sp, #24]
	str	x9, [sp, #32]
	bl	late.impl
	sub	sp, x29, #8
	ldp	x29, x30, [sp, #8]
	add	sp, sp, #32
	ret
	.size	late, .-late
	.globl	hfa
	.type	hfa, %function
	.balign	4
hfa:
	sub	sp, sp, #32
	stp	x29, x30, [sp, #8]
	add	x29, sp, #8
	str	x30, [sp]
	bl	hfa.impl
	sub	sp, x29, #8
	ldp	x29, x30, [sp, #8]
	add	sp, sp, #32
	ret
	.size	hfa, .-hfa
