#include "textflag.h"

// func preemptSignalPC() uintptr
TEXT ·preemptSignalPC(SB), NOSPLIT, $0-8
	LEAQ ·preemptSignal(SB), AX
	MOVQ AX, ret+0(FP)
	RET

// The handler of the signal with which Go preempts a thread, in front of Go's.
// If JavaScript was running (SP is on a JS stack), its next stack check has to
// call C++: see preempt.go. Called by the kernel with the C calling convention,
// on the signal stack: DI signal, SI siginfo, DX ucontext.
TEXT ·preemptSignal(SB), NOSPLIT|NOFRAME, $0-0
	MOVQ 160(DX), AX                  // uc_mcontext.rsp
	MOVQ ·goc_v8_js_stacks(SB), CX    // struct JSStackRange, src/execution/dual-stack.cc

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
