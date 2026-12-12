//go:build linux || darwin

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

// callGo (call.go): copy the argument area to 8(RSP) (where a callee
// finds its stack arguments), adjust pointer leaves, load the Go
// ABIInternal argument registers (R0-R15, F0-F15; closure context R26; g
// stays in R28) and call the funcval. Then store the result registers and
// copy the area back.
#define CALLGO(NAME, FRAME) \
TEXT NAME(SB), 0, $FRAME-8; \
	NO_LOCAL_POINTERS; \
	MOVD	c+0(FP), R19; \
	ADD	$8, RSP, R20; \
	CALL	prepGo<>(SB); \
	LDP	(c_ints+0)(R19), (R0, R1); \
	LDP	(c_ints+16)(R19), (R2, R3); \
	LDP	(c_ints+32)(R19), (R4, R5); \
	LDP	(c_ints+48)(R19), (R6, R7); \
	LDP	(c_ints+64)(R19), (R8, R9); \
	LDP	(c_ints+80)(R19), (R10, R11); \
	LDP	(c_ints+96)(R19), (R12, R13); \
	LDP	(c_ints+112)(R19), (R14, R15); \
	FLDPD	(c_floats+0)(R19), (F0, F1); \
	FLDPD	(c_floats+16)(R19), (F2, F3); \
	FLDPD	(c_floats+32)(R19), (F4, F5); \
	FLDPD	(c_floats+48)(R19), (F6, F7); \
	FLDPD	(c_floats+64)(R19), (F8, F9); \
	FLDPD	(c_floats+80)(R19), (F10, F11); \
	FLDPD	(c_floats+96)(R19), (F12, F13); \
	FLDPD	(c_floats+112)(R19), (F14, F15); \
	MOVD	c_fv(R19), R26; \
	MOVD	(R26), R20; \
	PCDATA	$PCDATA_StackMapIndex, $0; \
	BL	(R20); \
	MOVD	c+0(FP), R19; \
	STP	(R0, R1), (c_ints+0)(R19); \
	STP	(R2, R3), (c_ints+16)(R19); \
	STP	(R4, R5), (c_ints+32)(R19); \
	STP	(R6, R7), (c_ints+48)(R19); \
	STP	(R8, R9), (c_ints+64)(R19); \
	STP	(R10, R11), (c_ints+80)(R19); \
	STP	(R12, R13), (c_ints+96)(R19); \
	STP	(R14, R15), (c_ints+112)(R19); \
	FSTPD	(F0, F1), (c_floats+0)(R19); \
	FSTPD	(F2, F3), (c_floats+16)(R19); \
	FSTPD	(F4, F5), (c_floats+32)(R19); \
	FSTPD	(F6, F7), (c_floats+48)(R19); \
	FSTPD	(F8, F9), (c_floats+64)(R19); \
	FSTPD	(F10, F11), (c_floats+80)(R19); \
	FSTPD	(F12, F13), (c_floats+96)(R19); \
	FSTPD	(F14, F15), (c_floats+112)(R19); \
	ADD	$8, RSP, R20; \
	CALL	finGo<>(SB); \
	RET

CALLGO(·callGo256, 264)
CALLGO(·callGo4K, 4104)
CALLGO(·callGo32K, 32776)

// prepGo: R19 = c, R20 = the caller's argument area. Copies c's area
// there, then adjusts each pointer leaf (fixPointer in valist.go): an
// encoded uptr becomes hi + int32(low 32 bits), and an address in the
// stack as it was when the C call arrived (c.lo..c.hi) moves with the
// stack. Leaf: LR is the caller's to restore.
TEXT prepGo<>(SB), NOSPLIT|NOFRAME, $0-0
	MOVD	c_big(R19), R21
	CBNZ	R21, copy
	ADD	$c_area, R19, R21
copy:
	MOVD	c_n(R19), R22
	MOVD	R20, R23
copyloop:
	CBZ	R22, fixes
	MOVD.P	8(R21), R24
	MOVD.P	R24, 8(R23)
	SUB	$8, R22
	B	copyloop
fixes:
	MOVD	8(g), R25
	MOVD	c_lo(R19), R0
	MOVD	c_hi(R19), R1
	MOVD	c_fix(R19), R21
	MOVD	c_nfix(R19), R22
loop:
	CBZ	R22, done
	MOVW	(R21), R23
	CMP	$16, R23
	BGE	inarea
	ADD	$c_ints, R19, R24
	ADD	R23<<3, R24, R24
	B	fix
inarea:
	SUB	$16, R23, R23
	ADD	R23<<3, R20, R24
fix:
	MOVD	(R24), R23
	TBZ	$63, R23, notuptr
	MOVW	R23, R23
	ADD	R25, R23, R23
	B	store
notuptr:
	CMP	R0, R23
	BLO	store
	CMP	R1, R23
	BHS	store
	ADD	R25, R23, R23
	SUB	R1, R23, R23
store:
	MOVD	R23, (R24)
	ADD	$4, R21, R21
	SUB	$1, R22, R22
	B	loop
done:
	RET

// finGo: R19 = c, R20 = the caller's argument area. Copies it back to c's
// area (stack results).
TEXT finGo<>(SB), NOSPLIT|NOFRAME, $0-0
	MOVD	c_big(R19), R21
	CBNZ	R21, copy
	ADD	$c_area, R19, R21
copy:
	MOVD	c_n(R19), R22
	MOVD	R20, R23
copyloop:
	CBZ	R22, done
	MOVD.P	8(R23), R24
	MOVD.P	R24, 8(R21)
	SUB	$8, R22
	B	copyloop
done:
	RET
