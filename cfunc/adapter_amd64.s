//go:build linux

#include "textflag.h"
#include "funcdata.h"

// adapterEntry: a slot jumped here (jmp, not call), so the return address
// on the stack is the C caller's. R11 is the slot's data entry: its number
// at 0. Records the C caller's stack arguments in AX.
TEXT ·adapterEntry(SB), NOSPLIT|NOFRAME, $0-0
	LEAQ	8(SP), AX
	JMP	·adapter(SB)

// adapter: SysV arguments are in DI, SI, DX, CX, R8, R9 and X0-X7.
//
// Frame (after the assembler's BP push): 0(SP) the argument of dispatch,
// 8(SP) the frame struct (168 bytes, see frame.go), 176(SP) the SysV
// callee-saved registers Go may clobber. NOSPLIT: the argument registers
// must survive the prologue; the C caller left the usual nosplit room.
TEXT ·adapter(SB), NOSPLIT, $216-0
	NO_LOCAL_POINTERS
	MOVQ	DI, 8(SP)
	MOVQ	SI, 16(SP)
	MOVQ	DX, 24(SP)
	MOVQ	CX, 32(SP)
	MOVQ	R8, 40(SP)
	MOVQ	R9, 48(SP)
	MOVSD	X0, 72(SP)
	MOVSD	X1, 80(SP)
	MOVSD	X2, 88(SP)
	MOVSD	X3, 96(SP)
	MOVSD	X4, 104(SP)
	MOVSD	X5, 112(SP)
	MOVSD	X6, 120(SP)
	MOVSD	X7, 128(SP)
	MOVQ	AX, 136(SP)
	MOVQ	(R11), R11
	MOVQ	R11, 144(SP)
	MOVQ	BX, 176(SP)
	MOVQ	R12, 184(SP)
	MOVQ	R13, 192(SP)
	MOVQ	R14, 200(SP)
	MOVQ	R15, 208(SP)
	MOVQ	(TLS), CX
	MOVQ	0(CX), DX
	MOVQ	DX, 152(SP)
	MOVQ	8(CX), DX
	MOVQ	DX, 160(SP)
	LEAQ	8(SP), AX
	MOVQ	AX, 0(SP)
	CALL	·dispatch(SB)
	MOVQ	8(SP), AX
	MOVQ	16(SP), DX
	MOVSD	72(SP), X0
	MOVSD	80(SP), X1
	MOVQ	176(SP), BX
	MOVQ	184(SP), R12
	MOVQ	192(SP), R13
	MOVQ	200(SP), R14
	MOVQ	208(SP), R15
	RET

TEXT ·adapterEntryPC(SB), NOSPLIT, $0-8
	LEAQ	·adapterEntry(SB), AX
	MOVQ	AX, ret+0(FP)
	RET

TEXT ·stackBounds(SB), NOSPLIT, $0-16
	MOVQ	(TLS), CX
	MOVQ	0(CX), AX
	MOVQ	AX, lo+0(FP)
	MOVQ	8(CX), AX
	MOVQ	AX, hi+8(FP)
	RET
