#include "textflag.h"

// The handlers in front of Go's: see preempt_amd64.go. They are called by the
// kernel with the C calling convention, on the signal stack: DI signal, SI
// siginfo, DX ucontext. struct JSStackRange is in src/execution/dual-stack.cc
// of the patched V8: high, low, limits, next, state.

// func preemptSignalPC() uintptr
TEXT ·preemptSignalPC(SB), NOSPLIT, $0-8
	LEAQ ·preemptSignal(SB), AX
	MOVQ AX, ret+0(FP)
	RET

// func walkSignalPC() uintptr
TEXT ·walkSignalPC(SB), NOSPLIT, $0-8
	LEAQ ·walkSignal(SB), AX
	MOVQ AX, ret+0(FP)
	RET

// If JavaScript was running (SP is on a JS stack), its next stack check has to
// call C++.
TEXT ·preemptSignal(SB), NOSPLIT|NOFRAME, $0-0
	MOVQ 160(DX), AX                  // uc_mcontext.rsp
	MOVQ ·goc_v8_js_stacks(SB), CX

next:
	TESTQ CX, CX
	JEQ   chain
	MOVQ  0(CX), R8                   // high
	CMPQ  AX, R8
	JHI   other
	MOVQ  8(CX), R8                   // low
	CMPQ  AX, R8
	JLS   other
	MOVQ  16(CX), R8                  // StackGuard's thread_local_.jslimit_ and on
	MOVQ  $-2, 0(R8)                  // jslimit_ = kInterruptLimit
	MOVQ  $-2, 8(R8)                  // climit_
	MOVW  $0x0101, 16(R8)             // interrupt_requested_: optimized loops
	MOVB  $1, 18(R8)                  // without stores look at these

chain:
	MOVQ ·goPreemptSignal(SB), AX
	JMP  AX

other:
	MOVQ 24(CX), CX
	JMP  next

// Stands for the generated code that was running when a signal came, in a
// traceback or a profile. It is never called.
TEXT ·runningJavaScript(SB), NOSPLIT|NOFRAME, $0-0
	UNDEF

// The size of the copy of the ucontext: struct ucontext of the kernel is 304
// bytes. What follows it in the signal frame is copied, too.
#define CONTEXT 512

// If JavaScript was running, Go's handler gets a copy of the context in which
// the thread is at the frame of DualStackEnter (dual_stack_amd64.s): SP at
// its return address, PC at runningJavaScript. The DualStackState has the
// stack pointer of that frame while generated code runs.
TEXT ·walkSignal(SB), NOSPLIT|NOFRAME, $0-0
	MOVQ 160(DX), AX                  // uc_mcontext.rsp
	MOVQ ·goc_v8_js_stacks(SB), CX

walknext:
	TESTQ CX, CX
	JEQ   walkchain
	MOVQ  0(CX), R8                   // high
	CMPQ  AX, R8
	JHI   walkother
	MOVQ  8(CX), R8                   // low
	CMPQ  AX, R8
	JLS   walkother
	MOVQ  32(CX), R8                  // state
	TESTQ R8, R8
	JEQ   walkchain
	MOVQ  8(R8), R9                   // state->cpp_sp
	// SP is 8 past 16 bytes; the call wants it on 16 bytes.
	SUBQ  $(CONTEXT+8), SP
	XORL  R10, R10

copy:
	MOVQ (DX)(R10*1), R11
	MOVQ R11, (SP)(R10*1)
	ADDQ $8, R10
	CMPQ R10, $CONTEXT
	JLT  copy
	LEAQ 200(R9), R10                 // the return address of DualStackEnter
	MOVQ R10, 160(SP)                 // uc_mcontext.rsp
	MOVQ 192(R9), R10                 // BP that DualStackEnter saved
	MOVQ R10, 120(SP)                 // uc_mcontext.rbp
	LEAQ ·runningJavaScript(SB), R10
	MOVQ R10, 168(SP)                 // uc_mcontext.rip
	MOVQ SP, DX
	LEAQ ·goSignal(SB), AX
	MOVQ (AX)(DI*8), AX
	CALL AX
	ADDQ $(CONTEXT+8), SP
	RET

walkchain:
	LEAQ ·goSignal(SB), AX
	MOVQ (AX)(DI*8), AX
	JMP  AX

walkother:
	MOVQ 24(CX), CX
	JMP  walknext
