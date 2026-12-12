//go:build (linux && amd64) || (linux && arm64) || (darwin && arm64)

// Package ccall calls a C function pointer from Go, as goc's C would, for
// cfunc's tests.
package ccall

// Call2 calls the C function fn(a, b) with two integer arguments and
// returns its integer result.
func Call2(fn uintptr, a, b uint64) uint64
