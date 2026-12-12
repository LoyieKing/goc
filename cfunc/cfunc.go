//go:build (linux && amd64) || (linux && arm64) || (darwin && arm64)

// Package cfunc turns Go functions, closures included, into C function
// pointers for C compiled by goc (docs/language.md §8.7).
//
//	f := cfunc.New(func(a, b int64) int64 { return a + b*k })
//	defer f.Free()
//	lib_fold(f, 4) // C: int64_t lib_fold(int64_t (*fn)(int64_t, int64_t), int64_t n)
//
// The C side sees an ordinary function pointer. Each Func is a small piece
// of code (a trampoline) that records its own number and jumps to one
// assembly adapter, which saves the C argument registers and calls into
// Go. Go looks the function up by number and calls it directly with Go's
// register calling convention: New works out once, from the function's
// type, where each argument arrives from C and where Go wants it, and each
// call only moves the words (no reflection). There is no fixed limit on
// the number of Funcs. The trampolines' code is mapped from the executable
// file; no memory is made executable at run time (see StaticTrampolines).
//
// Parameter and result types, with the C types they stand for:
//
//   - integers of any size, bool, uintptr, float32, float64: the C scalar
//     of the same size (int32_t, _Bool, double, ...);
//   - pointers and unsafe.Pointer: any C pointer;
//   - structs of these (arrays allowed as fields): the C struct with the
//     same fields, passed and returned by value;
//   - string, slices, interfaces: goc_string, goc_slice, goc_iface;
//   - a VaList as the last parameter: the variadic part (...) of a
//     variadic C function.
//
// Two or more results are returned as a C struct with those fields in
// order (func() (int32, float64) is struct { int32_t a; double b; }). A
// Go variadic function (...T) has no C counterpart: use VaList.
//
// A pointer argument (a field included) that points into the C caller's
// stack is valid only during the call; it follows the stack if the stack
// moves, as a Go pointer does. A result must not point into the Go heap
// unless Go keeps that memory reachable.
//
// The function runs on the goroutine whose C code called the pointer, like
// any Go function C calls (docs/language.md §8.4-8.6): it may call C again,
// and a panic unwinds through the C frames.
package cfunc

import (
	"fmt"
	"reflect"
	"sync"
)

// Func is a C function pointer that calls a Go function. Pass it to C where
// C takes a function pointer (declare the parameter as cfunc.Func or
// uintptr in Go). It stays valid until Free.
type Func uintptr

var (
	mu   sync.RWMutex
	sigs []*sig              // by trampoline number
	free []uint32            // numbers of freed trampolines
	byPC = map[Func]uint32{} // trampoline address -> number
)

// New returns a C function pointer that calls fn, which must be a func of
// the supported types (see the package comment). It panics otherwise.
func New(fn any) Func {
	v := reflect.ValueOf(fn)
	if v.Kind() != reflect.Func || v.IsNil() {
		panic(fmt.Sprintf("cfunc.New: %T is not a non-nil func", fn))
	}
	s, err := plan(v)
	if err != nil {
		panic("cfunc.New: " + err.Error())
	}
	mu.Lock()
	defer mu.Unlock()
	var n uint32
	if k := len(free); k > 0 {
		n = free[k-1]
		free = free[:k-1]
	} else {
		n = uint32(len(sigs))
		sigs = append(sigs, nil)
	}
	ensureSlot(n)
	s.addr = Func(slotAddr(n))
	sigs[n] = s
	byPC[s.addr] = n
	return s.addr
}

// Free releases f. C must not call it afterwards: its trampoline is given
// to a later New.
func (f Func) Free() {
	mu.Lock()
	defer mu.Unlock()
	n, ok := byPC[f]
	if !ok {
		panic(fmt.Sprintf("cfunc: Free of %#x, which is not a live Func", uintptr(f)))
	}
	delete(byPC, f)
	sigs[n] = nil
	free = append(free, n)
}
