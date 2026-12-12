//go:build linux

#include "textflag.h"
#include "funcdata.h"

// goCall offsets (call.go).
#define c_fv 0
#define c_lo 8
#define c_hi 16
#define c_fix 24
#define c_nfix 32
#define c_n 40
#define c_big 48
#define c_ints 56
#define c_floats 184
#define c_area 312

// callGo (call.go): copy the argument area to the bottom of this frame
// (where a callee finds its stack arguments), adjust pointer leaves, load
// the Go ABIInternal argument registers (RAX, RBX, RCX, RDI, RSI, R8-R11,
// X0-X14; closure context DX; g in R14; X15 zero) and call the funcval.
// Then store the result registers and copy the area back.
#define CALLGO(NAME, FRAME) \
TEXT NAME(SB), 0, $FRAME-8; \
	NO_LOCAL_POINTERS; \
	MOVQ	c+0(FP), R12; \
	MOVQ	SP, DI; \
	CALL	prepGo<>(SB); \
	MOVQ	(c_ints+8)(R12), BX; \
	MOVQ	(c_ints+16)(R12), CX; \
	MOVQ	(c_ints+24)(R12), DI; \
	MOVQ	(c_ints+32)(R12), SI; \
	MOVQ	(c_ints+40)(R12), R8; \
	MOVQ	(c_ints+48)(R12), R9; \
	MOVQ	(c_ints+56)(R12), R10; \
	MOVQ	(c_ints+64)(R12), R11; \
	MOVQ	(c_ints+0)(R12), AX; \
	MOVSD	(c_floats+0)(R12), X0; \
	MOVSD	(c_floats+8)(R12), X1; \
	MOVSD	(c_floats+16)(R12), X2; \
	MOVSD	(c_floats+24)(R12), X3; \
	MOVSD	(c_floats+32)(R12), X4; \
	MOVSD	(c_floats+40)(R12), X5; \
	MOVSD	(c_floats+48)(R12), X6; \
	MOVSD	(c_floats+56)(R12), X7; \
	MOVSD	(c_floats+64)(R12), X8; \
	MOVSD	(c_floats+72)(R12), X9; \
	MOVSD	(c_floats+80)(R12), X10; \
	MOVSD	(c_floats+88)(R12), X11; \
	MOVSD	(c_floats+96)(R12), X12; \
	MOVSD	(c_floats+104)(R12), X13; \
	MOVSD	(c_floats+112)(R12), X14; \
	MOVQ	c_fv(R12), DX; \
	MOVQ	(TLS), R14; \
	XORPS	X15, X15; \
	MOVQ	(DX), R12; \
	PCDATA	$PCDATA_StackMapIndex, $0; \
	CALL	R12; \
	MOVQ	c+0(FP), R12; \
	MOVQ	AX, (c_ints+0)(R12); \
	MOVQ	BX, (c_ints+8)(R12); \
	MOVQ	CX, (c_ints+16)(R12); \
	MOVQ	DI, (c_ints+24)(R12); \
	MOVQ	SI, (c_ints+32)(R12); \
	MOVQ	R8, (c_ints+40)(R12); \
	MOVQ	R9, (c_ints+48)(R12); \
	MOVQ	R10, (c_ints+56)(R12); \
	MOVQ	R11, (c_ints+64)(R12); \
	MOVSD	X0, (c_floats+0)(R12); \
	MOVSD	X1, (c_floats+8)(R12); \
	MOVSD	X2, (c_floats+16)(R12); \
	MOVSD	X3, (c_floats+24)(R12); \
	MOVSD	X4, (c_floats+32)(R12); \
	MOVSD	X5, (c_floats+40)(R12); \
	MOVSD	X6, (c_floats+48)(R12); \
	MOVSD	X7, (c_floats+56)(R12); \
	MOVSD	X8, (c_floats+64)(R12); \
	MOVSD	X9, (c_floats+72)(R12); \
	MOVSD	X10, (c_floats+80)(R12); \
	MOVSD	X11, (c_floats+88)(R12); \
	MOVSD	X12, (c_floats+96)(R12); \
	MOVSD	X13, (c_floats+104)(R12); \
	MOVSD	X14, (c_floats+112)(R12); \
	MOVQ	SP, SI; \
	CALL	finGo<>(SB); \
	RET

CALLGO(·callGo256, 256)
CALLGO(·callGo4K, 4096)
CALLGO(·callGo32K, 32768)

// prepGo: R12 = c, DI = the caller's argument area. Copies c's area there,
// then adjusts each pointer leaf (fixPointer in valist.go): an encoded
// uptr becomes hi + int32(low 32 bits), and an address in the stack as it
// was when the C call arrived (c.lo..c.hi) moves with the stack.
TEXT prepGo<>(SB), NOSPLIT|NOFRAME, $0-0
	MOVQ	DI, R8
	MOVQ	c_big(R12), SI
	TESTQ	SI, SI
	JNE	inline
	LEAQ	c_area(R12), SI
inline:
	MOVQ	c_n(R12), CX
	SHRQ	$3, CX
	REP; MOVSQ
	MOVQ	(TLS), R13
	MOVQ	8(R13), R13
	MOVQ	c_fix(R12), SI
	MOVQ	c_nfix(R12), CX
loop:
	TESTQ	CX, CX
	JEQ	done
	MOVLQSX	(SI), AX
	CMPQ	AX, $16
	JGE	inarea
	LEAQ	c_ints(R12)(AX*8), DI
	JMP	fix
inarea:
	LEAQ	-128(R8)(AX*8), DI
fix:
	MOVQ	(DI), BX
	BTQ	$63, BX
	JCC	notuptr
	MOVLQSX	BX, BX
	ADDQ	R13, BX
	JMP	store
notuptr:
	CMPQ	BX, c_lo(R12)
	JCS	store
	CMPQ	BX, c_hi(R12)
	JCC	store
	ADDQ	R13, BX
	SUBQ	c_hi(R12), BX
store:
	MOVQ	BX, (DI)
	ADDQ	$4, SI
	DECQ	CX
	JMP	loop
done:
	RET

// finGo: R12 = c, SI = the caller's argument area. Copies it back to c's
// area (stack results).
TEXT finGo<>(SB), NOSPLIT|NOFRAME, $0-0
	MOVQ	c_big(R12), DI
	TESTQ	DI, DI
	JNE	big
	LEAQ	c_area(R12), DI
big:
	MOVQ	c_n(R12), CX
	SHRQ	$3, CX
	REP; MOVSQ
	RET
