// Go 1.24 arm64 ABIInternal -> AAPCS64 entry thunks — generated
	.text
	.globl	sum9
	.type	sum9, %function
	.balign	4
sum9:
	sub	sp, sp, #32
	stp	x29, x30, [sp, #8]
	add	x29, sp, #8
	str	x30, [sp]
	sub	sp, sp, #32
	str	x30, [sp]
	str	x8, [sp, #16]
	bl	sum9.impl
	sub	sp, x29, #8
	ldp	x29, x30, [sp, #8]
	add	sp, sp, #32
	ret
	.size	sum9, .-sum9
	.globl	box
	.type	box, %function
	.balign	4
box:
	sub	sp, sp, #32
	stp	x29, x30, [sp, #8]
	add	x29, sp, #8
	str	x30, [sp]
	bl	box.impl
	sub	sp, x29, #8
	ldp	x29, x30, [sp, #8]
	add	sp, sp, #32
	ret
	.size	box, .-box
