//go:build linux || darwin

#include "textflag.h"
#include "funcdata.h"

TEXT ·Call2(SB), 0, $16-32
	NO_LOCAL_POINTERS
	MOVD	fn+0(FP), R9
	MOVD	a+8(FP), R0
	MOVD	b+16(FP), R1
	BL	(R9)
	MOVD	R0, ret+24(FP)
	RET
