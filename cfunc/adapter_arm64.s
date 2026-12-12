//go:build linux || darwin

#include "textflag.h"
#include "funcdata.h"

// adapterEntry: a slot branched here (br, not bl), so LR is the C caller's
// return address and SP the C caller's. R10 is the slot's data entry: its
// number at 0. Records the C caller's stack arguments in R9: goc C passes
// them above a 16-byte LR area at 0(SP) (internal/lower a64LRArea).
TEXT ·adapterEntry(SB), NOSPLIT|NOFRAME, $0-0
	ADD	$16, RSP, R9
	B	·adapter(SB)

// adapter: AAPCS64 arguments are in R0-R7 and F0-F7, the result buffer of
// a large result in R8; g is in R28 on both sides.
//
// Two frames, each at most 0xF0 bytes: for larger frames the Go assembler's
// prologue uses a scratch register (R20 or R27, depending on the Go
// version), which is callee-saved in C and would be lost before we could
// save it. adapter saves the AAPCS64 callee-saved registers Go may clobber
// (R19-R27, F8-F15) at 8(RSP); adapter2 builds the frame struct and calls
// dispatch. NOSPLIT: the argument registers must survive the prologues.
TEXT ·adapter(SB), NOSPLIT, $144-0
	NO_LOCAL_POINTERS
	MOVD	R19, 8(RSP)
	MOVD	R20, 16(RSP)
	MOVD	R21, 24(RSP)
	MOVD	R22, 32(RSP)
	MOVD	R23, 40(RSP)
	MOVD	R24, 48(RSP)
	MOVD	R25, 56(RSP)
	MOVD	R26, 64(RSP)
	MOVD	R27, 72(RSP)
	FMOVD	F8, 80(RSP)
	FMOVD	F9, 88(RSP)
	FMOVD	F10, 96(RSP)
	FMOVD	F11, 104(RSP)
	FMOVD	F12, 112(RSP)
	FMOVD	F13, 120(RSP)
	FMOVD	F14, 128(RSP)
	FMOVD	F15, 136(RSP)
	CALL	·adapter2(SB)
	MOVD	8(RSP), R19
	MOVD	16(RSP), R20
	MOVD	24(RSP), R21
	MOVD	32(RSP), R22
	MOVD	40(RSP), R23
	MOVD	48(RSP), R24
	MOVD	56(RSP), R25
	MOVD	64(RSP), R26
	MOVD	72(RSP), R27
	FMOVD	80(RSP), F8
	FMOVD	88(RSP), F9
	FMOVD	96(RSP), F10
	FMOVD	104(RSP), F11
	FMOVD	112(RSP), F12
	FMOVD	120(RSP), F13
	FMOVD	128(RSP), F14
	FMOVD	136(RSP), F15
	RET

// adapter2: 8(RSP) the argument of dispatch, 16(RSP) the frame struct (168
// bytes, see frame.go). Returns dispatch's results in R0-R1 and F0-F3.
TEXT ·adapter2(SB), NOSPLIT, $184-0
	NO_LOCAL_POINTERS
	MOVD	R0, 16(RSP)
	MOVD	R1, 24(RSP)
	MOVD	R2, 32(RSP)
	MOVD	R3, 40(RSP)
	MOVD	R4, 48(RSP)
	MOVD	R5, 56(RSP)
	MOVD	R6, 64(RSP)
	MOVD	R7, 72(RSP)
	FMOVD	F0, 80(RSP)
	FMOVD	F1, 88(RSP)
	FMOVD	F2, 96(RSP)
	FMOVD	F3, 104(RSP)
	FMOVD	F4, 112(RSP)
	FMOVD	F5, 120(RSP)
	FMOVD	F6, 128(RSP)
	FMOVD	F7, 136(RSP)
	MOVD	R9, 144(RSP)
	MOVD	(R10), R10
	MOVD	R10, 152(RSP)
	MOVD	0(g), R11
	MOVD	R11, 160(RSP)
	MOVD	8(g), R11
	MOVD	R11, 168(RSP)
	MOVD	R8, 176(RSP)
	ADD	$16, RSP, R11
	MOVD	R11, 8(RSP)
	CALL	·dispatch(SB)
	MOVD	16(RSP), R0
	MOVD	24(RSP), R1
	FMOVD	80(RSP), F0
	FMOVD	88(RSP), F1
	FMOVD	96(RSP), F2
	FMOVD	104(RSP), F3
	RET

TEXT ·adapterEntryPC(SB), NOSPLIT, $0-8
	MOVD	$·adapterEntry(SB), R0
	MOVD	R0, ret+0(FP)
	RET

TEXT ·stackBounds(SB), NOSPLIT, $0-16
	MOVD	0(g), R0
	MOVD	R0, lo+0(FP)
	MOVD	8(g), R0
	MOVD	R0, hi+8(FP)
	RET

// flushICache(p, n uintptr): make n bytes of freshly written code at p
// visible to instruction fetch (dc cvau / ic ivau by 64-byte lines).
TEXT ·flushICache(SB), NOSPLIT, $0-16
	MOVD	p+0(FP), R0
	MOVD	n+8(FP), R1
	ADD	R0, R1, R1
	AND	$~63, R0, R0
	MOVD	R0, R2
dc:
	WORD	$0xd50b7b22 // dc cvau, x2
	ADD	$64, R2, R2
	CMP	R1, R2
	BLO	dc
	WORD	$0xd5033b9f // dsb ish
	MOVD	R0, R2
ic:
	WORD	$0xd50b7522 // ic ivau, x2
	ADD	$64, R2, R2
	CMP	R1, R2
	BLO	ic
	WORD	$0xd5033b9f // dsb ish
	WORD	$0xd5033fdf // isb
	RET
