// The two places where V8 changes stacks (src/execution/dual-stack.h in the
// patched V8), for a C++ stack that is a goroutine stack. Generated code runs
// on the JS stack, which Go never sees.
//
// While generated code calls a C++ function, Go finds on the goroutine stack
//
//     frame of the C++ function
//     return address in DualStackCallout
//     frame of DualStackEnter              <- SP when Callout calls
//     return address into the caller of DualStackEnter
//
// so at its call DualStackCallout has the frame size of DualStackEnter, for
// traceback and for a stack that moves. The offsets are V8's kDualStack*
// constants and the ones generated code uses.

#include "textflag.h"
#include "funcdata.h"

// The frame of DualStackEnter, from SP:
//     0  outgoing stack arguments of C++ functions called from generated code
//   128  state
//   136  js_sp of the enclosing activation
//   144  cpp_sp of the enclosing activation
//   152  R15, R14, R13, R12, BX
//   192  BP             <- BP
//   200  return address
//
// No word of it is a pointer for Go: the callee-saved registers go back to the
// caller unchanged, and code made by goc corrects its own after each call.
//
// uintptr_t DualStackEnter(DualStackState* DI, uintptr_t code SI, const uintptr_t* args DX, size_t argc CX)
TEXT ·DualStackEnter·impl(SB), NOSPLIT, $192-0
	NO_LOCAL_POINTERS
	MOVQ BX, 184(SP)
	MOVQ R12, 176(SP)
	MOVQ R13, 168(SP)
	MOVQ R14, 160(SP)
	MOVQ R15, 152(SP)
	MOVQ 0(DI), R8
	MOVQ 8(DI), R9
	MOVQ DI, 128(SP)
	MOVQ R8, 136(SP)
	MOVQ R9, 144(SP)
	MOVQ SP, 8(DI)
	MOVQ DI, BX
	MOVQ SI, R11
	MOVQ DX, R10
	// Arguments 6 and up go on the JS stack.
	MOVQ CX, AX
	SUBQ $6, AX
	JLS  registers
	LEAQ 1(AX), R9
	ANDQ $-2, R9
	SHLQ $3, R9
	SUBQ R9, R8

copy:
	MOVQ 40(R10)(AX*8), R9
	MOVQ R9, -8(R8)(AX*8)
	DECQ AX
	JNE  copy

registers:
	MOVQ 0(R10), DI
	MOVQ 8(R10), SI
	MOVQ 16(R10), DX
	MOVQ 24(R10), CX
	MOVQ 40(R10), R9
	MOVQ R8, SP
	MOVQ 32(R10), R8
	// Generated code saves callee-saved registers on the JS stack. Addresses of
	// the goroutine stack must not get there.
	XORL R10, R10
	XORL BP, BP
	XORL R12, R12
	XORL R13, R13
	XORL R14, R14
	XORL R15, R15
	CALL R11
	MOVQ 8(BX), SP
	MOVQ 136(SP), CX
	MOVQ 144(SP), DX
	MOVQ CX, 0(BX)
	MOVQ DX, 8(BX)
	MOVQ 152(SP), R15
	MOVQ 160(SP), R14
	MOVQ 168(SP), R13
	MOVQ 176(SP), R12
	MOVQ 184(SP), BX
	RET

// Called by generated code, on the JS stack: target in R10, DualStackState* in
// R11, arguments and results as in C.
//
// SP changes stacks in XCHGQ, whose write to SP the assembler does not see: a
// function that it marks SPWRITE ends a traceback, and a stack that moves then
// has "unexpected SPWRITE function". The mark would be wrong here, because the
// SP table is right wherever Go can look: whenever SP is on the goroutine
// stack, 8(SP) after PUSHQ and 200(SP) after ADJSP are the return address into
// the caller of DualStackEnter. ADJSP is a real subtraction.
TEXT ·DualStackCallout·impl(SB), NOSPLIT|NOFRAME, $0-0
	NO_LOCAL_POINTERS
	PUSHQ BP
	MOVQ  SP, 0(R11)
	MOVQ  8(R11), BP
	ADDQ  $192, BP
	XCHGQ SP, BP
	ADJSP $192
	LEAQ  192(SP), BP
	CALL  R10
	// SP is right even if the goroutine stack has moved; the rest follows.
	MOVQ  128(SP), R11
	MOVQ  SP, 8(R11)
	MOVQ  0(R11), R10
	ADJSP $-192
	XCHGQ SP, R10
	POPQ  BP
	RET

// d8 --check-dual-stack is for V8's own compiler.
TEXT ·DualStackCheckedCallout·impl(SB), NOSPLIT|NOFRAME, $0-0
	UNDEF
