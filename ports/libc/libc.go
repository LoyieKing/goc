// Package libc is musl for C and C++ code compiled by goc: the Go side of the
// port. A program that links the objects of ports/libc imports this package;
// its init function sets the C library up before the importing packages are
// initialised, with their C++ global constructors.
//
// A goroutine is what C calls a thread. See README.md.
package libc

import (
	"os"
	"syscall"
	"unsafe"
)

func goc_libc_init(env *byte, envLen, envCount int64, name *byte, aux *uint64, auxWords int64)
func goc_libc_flush() int32
func goc_libc_exit(code int32)

const (
	atPageSize = 6
	atNull     = 0
)

func init() {
	env := []byte{}
	n := int64(0)
	for _, v := range syscall.Environ() {
		env = append(append(env, v...), 0)
		n++
	}
	name := ""
	if len(os.Args) > 0 {
		name = os.Args[0]
	}
	aux := auxv()
	goc_libc_init(&append(env, 0)[0], int64(len(env)), n, &append([]byte(name), 0)[0], &aux[0], int64(len(aux)))
}

// auxv is what the kernel told the process at its start, as pairs of words.
func auxv() []uint64 {
	var v []uint64
	if b, err := os.ReadFile("/proc/self/auxv"); err == nil {
		for ; len(b) >= 16; b = b[16:] {
			w := (*[2]uint64)(unsafe.Pointer(&append([]byte(nil), b[:16]...)[0]))
			if w[0] == atNull {
				break
			}
			v = append(v, w[0], w[1])
		}
	}
	if len(v) == 0 {
		v = []uint64{atPageSize, uint64(os.Getpagesize())}
	}
	return v
}

// Flush writes what C's stdio streams still buffer. Go does not run C's
// exit handlers: call it before the program ends, unless it ends with Exit.
func Flush() bool { return goc_libc_flush() == 0 }

// Exit is C's exit: the functions given to atexit run, stdio is flushed, and
// the process ends. Destructors of C++ globals do not run.
func Exit(code int) { goc_libc_exit(int32(code)) }
