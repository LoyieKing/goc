//go:build linux

#include "textflag.h"
#include "funcdata.h"

TEXT ·Call2(SB), 0, $32-32
	NO_LOCAL_POINTERS
	MOVQ	fn+0(FP), AX
	MOVQ	a+8(FP), DI
	MOVQ	b+16(FP), SI
	CALL	AX
	MOVQ	AX, ret+24(FP)
	RET
