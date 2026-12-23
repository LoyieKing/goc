//go:build linux

package v8

import (
	"syscall"
	"unsafe"
)

// Go stops the world for a garbage collection, and takes the processor from a
// goroutine that has run for long, by making the next function prologue yield,
// and by a signal (SIGURG) for code that calls nothing. Go's handler of the
// signal can do nothing with generated code of V8. But that looks in every loop
// whether somebody wants to interrupt JavaScript, by a stack limit or a flag,
// and calls C++ if so. C++ compiled by goc has prologues.
//
// So a handler in front of Go's sets the limit and the flags if the signal
// arrived in JavaScript. (A goroutine that watches how long JavaScript runs would not do:
// it stands still, too, when Go stops the world.)
//
// Go also walks the stack of the thread that a signal interrupted, for a
// traceback (SIGQUIT) or a CPU profile (SIGPROF). It does not know generated
// code, nor that the stack pointer is on the JS stack. A handler in front of
// Go's gives it a copy of the context in which the thread is about to enter
// generated code: at runningJavaScript, called by the caller of
// DualStackEnter on the goroutine stack. The thread itself goes on from where
// it was.

const sigPreempt = syscall.SIGURG

type sigaction struct {
	handler  uintptr
	flags    uint64
	restorer uintptr
	mask     uint64
}

// goPreemptSignal is Go's handler of SIGURG; goSignal has Go's handlers of the
// signals of walkSignal, by number.
var (
	goPreemptSignal uintptr
	goSignal        [65]uintptr
)

func preemptSignalPC() uintptr
func walkSignalPC() uintptr

func init() {
	goPreemptSignal = inFront(sigPreempt, preemptSignalPC())
	for _, sig := range []syscall.Signal{syscall.SIGQUIT, syscall.SIGPROF} {
		goSignal[sig] = inFront(sig, walkSignalPC())
	}
}

// inFront puts handler in front of the handler of sig, which it returns. If
// there is none (the default action, or the signal is ignored), it does
// nothing and returns 0.
func inFront(sig syscall.Signal, handler uintptr) uintptr {
	var a sigaction
	if _, _, e := syscall.RawSyscall6(syscall.SYS_RT_SIGACTION, uintptr(sig), 0, uintptr(unsafe.Pointer(&a)), 8, 0, 0); e != 0 {
		panic("v8: rt_sigaction: " + e.Error())
	}
	if a.handler <= 1 {
		return 0
	}
	old := a.handler
	a.handler = handler
	if _, _, e := syscall.RawSyscall6(syscall.SYS_RT_SIGACTION, uintptr(sig), uintptr(unsafe.Pointer(&a)), 0, 8, 0, 0); e != 0 {
		panic("v8: rt_sigaction: " + e.Error())
	}
	return old
}
