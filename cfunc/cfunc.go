//go:build (linux && amd64) || (linux && arm64) || (darwin && arm64)

// Package cfunc turns Go functions, closures included, into C function
// pointers for C compiled by goc (docs/language.md §8.7).
//
//	f := cfunc.New(func(a, b int64) int64 { return a + b*k })
//	defer f.Free()
//	lib_fold(f, 4) // C: int64_t lib_fold(int64_t (*fn)(int64_t, int64_t), int64_t n)
//
// The C side sees an ordinary function pointer. Each Func is a small piece
// of code (a trampoline) made at run time in an executable page: it records
// its own number and jumps to one assembly adapter, which saves the C
// argument registers and calls into Go; Go looks the function up by number,
// turns the C arguments into Go values by the function's type, calls it and
// hands the result back in the C result register. There is no fixed limit
// on the number of Funcs.
//
// Parameter and result types: signed and unsigned integers of any size,
// bool, uintptr, float32, float64, unsafe.Pointer and pointer types; at
// most one result. They follow the C types of the same size (int64_t,
// double, T *, ...). A C struct passed by value, a variadic C function and
// more than one result are not supported. A pointer argument that points
// into the C caller's stack is valid only during the call.
//
// The function runs on the goroutine whose C code called the pointer, like
// any Go function C calls (docs/language.md §8.4-8.6): it may call C again,
// and a panic unwinds through the C frames.
package cfunc

import (
	"fmt"
	"math"
	"reflect"
	"runtime"
	"sync"
	"syscall"
	"unsafe"
)

// Func is a C function pointer that calls a Go function. Pass it to C where
// C takes a function pointer (declare the parameter as cfunc.Func or
// uintptr in Go). It stays valid until Free.
type Func uintptr

const trampBytes = 32

// A sig is how one Go function takes its C arguments.
type sig struct {
	fn   reflect.Value
	in   []argLoc
	out  reflect.Type // nil: void
	addr Func
}

// argLoc is where a C argument arrives: an integer or float register, or
// an offset in the caller's stack arguments.
type argLoc struct {
	t     reflect.Type
	float bool
	reg   int // -1: on the stack
	stack uintptr
	size  uintptr
}

var (
	mu    sync.RWMutex
	sigs  []*sig              // by trampoline number
	free  []uint32            // numbers of freed trampolines
	byPC  = map[Func]uint32{} // trampoline address -> number
	pages []uintptr           // trampoline pages, in number order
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
		if int(n)%perPage() == 0 {
			addPage(n)
		}
		sigs = append(sigs, nil)
	}
	s.addr = Func(pages[int(n)/perPage()] + uintptr(int(n)%perPage())*trampBytes)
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

func perPage() int { return syscall.Getpagesize() / trampBytes }

// addPage maps a page of trampolines numbered from first on, writes their
// code and makes it executable. The code never changes afterwards.
func addPage(first uint32) {
	size := syscall.Getpagesize()
	mem, err := syscall.Mmap(-1, 0, size, syscall.PROT_READ|syscall.PROT_WRITE,
		syscall.MAP_ANON|syscall.MAP_PRIVATE)
	if err != nil {
		panic("cfunc: mmap: " + err.Error())
	}
	target := adapterPC()
	for i := 0; i < size/trampBytes; i++ {
		writeTrampoline(mem[i*trampBytes:(i+1)*trampBytes], first+uint32(i), target)
	}
	base := uintptr(unsafe.Pointer(&mem[0]))
	flushCode(base, uintptr(size))
	if err := syscall.Mprotect(mem, syscall.PROT_READ|syscall.PROT_EXEC); err != nil {
		panic("cfunc: mprotect: " + err.Error())
	}
	pages = append(pages, base)
}

// plan works out where each C argument of fn arrives.
func plan(v reflect.Value) (*sig, error) {
	t := v.Type()
	if t.IsVariadic() {
		return nil, fmt.Errorf("%v is variadic", t)
	}
	if t.NumOut() > 1 {
		return nil, fmt.Errorf("%v has more than one result", t)
	}
	s := &sig{fn: v}
	if t.NumOut() == 1 {
		if _, ok := kindSize(t.Out(0)); !ok {
			return nil, fmt.Errorf("result type %v has no C counterpart", t.Out(0))
		}
		s.out = t.Out(0)
	}
	ints, floats := 0, 0
	var stack uintptr
	for i := 0; i < t.NumIn(); i++ {
		at := t.In(i)
		size, ok := kindSize(at)
		if !ok {
			return nil, fmt.Errorf("parameter %d type %v has no C counterpart", i, at)
		}
		l := argLoc{t: at, size: size, reg: -1}
		l.float = at.Kind() == reflect.Float32 || at.Kind() == reflect.Float64
		switch {
		case l.float && floats < 8:
			l.reg = floats
			floats++
		case !l.float && ints < intRegs:
			l.reg = ints
			ints++
		default:
			// Stack arguments: 8-byte slots, except on darwin/arm64,
			// where each takes its natural size and alignment.
			slot := uintptr(8)
			if runtime.GOOS == "darwin" {
				slot = size
			}
			stack = (stack + slot - 1) &^ (slot - 1)
			l.stack = stack
			stack += slot
		}
		s.in = append(s.in, l)
	}
	return s, nil
}

func kindSize(t reflect.Type) (uintptr, bool) {
	switch t.Kind() {
	case reflect.Bool, reflect.Int8, reflect.Uint8:
		return 1, true
	case reflect.Int16, reflect.Uint16:
		return 2, true
	case reflect.Int32, reflect.Uint32, reflect.Float32:
		return 4, true
	case reflect.Int, reflect.Uint, reflect.Int64, reflect.Uint64, reflect.Uintptr,
		reflect.Float64, reflect.Ptr, reflect.UnsafePointer:
		return 8, true
	}
	return 0, false
}

// dispatch is called by the adapter with the C arguments it saved.
func dispatch(f *frame) {
	mu.RLock()
	var s *sig
	if f.index < uint64(len(sigs)) {
		s = sigs[f.index]
	}
	mu.RUnlock()
	if s == nil {
		panic(fmt.Sprintf("cfunc: C called trampoline %d after its Func was freed", f.index))
	}
	// The stack may have moved since the adapter saved the raw words (this
	// function's own prologue can grow it): move what pointed into it.
	lo, hi := stackBounds()
	delta := hi - f.hi
	moved := func(p uintptr) uintptr {
		if delta != 0 && p >= f.lo && p < f.hi {
			return p + delta
		}
		return p
	}
	stackArgs := moved(f.stack)
	_ = lo
	args := make([]reflect.Value, len(s.in))
	for i, l := range s.in {
		var w uint64
		switch {
		case l.reg >= 0 && l.float:
			w = f.floats[l.reg]
		case l.reg >= 0:
			w = f.ints[l.reg]
		default:
			w = *(*uint64)(unsafe.Pointer(stackArgs + l.stack))
		}
		args[i] = toValue(l.t, w, hi, moved)
	}
	out := s.fn.Call(args)
	if s.out != nil {
		f.retInt, f.retFloat = fromValue(out[0])
	}
}

// toValue makes a Go value of type t from the C argument word w.
func toValue(t reflect.Type, w uint64, hi uintptr, moved func(uintptr) uintptr) reflect.Value {
	v := reflect.New(t).Elem()
	switch t.Kind() {
	case reflect.Bool:
		v.SetBool(uint8(w) != 0)
	case reflect.Int8:
		v.SetInt(int64(int8(w)))
	case reflect.Int16:
		v.SetInt(int64(int16(w)))
	case reflect.Int32:
		v.SetInt(int64(int32(w)))
	case reflect.Int, reflect.Int64:
		v.SetInt(int64(w))
	case reflect.Uint8:
		v.SetUint(uint64(uint8(w)))
	case reflect.Uint16:
		v.SetUint(uint64(uint16(w)))
	case reflect.Uint32:
		v.SetUint(uint64(uint32(w)))
	case reflect.Uint, reflect.Uint64, reflect.Uintptr:
		v.SetUint(w)
	case reflect.Float32:
		v.SetFloat(float64(math.Float32frombits(uint32(w))))
	case reflect.Float64:
		v.SetFloat(math.Float64frombits(w))
	case reflect.Ptr, reflect.UnsafePointer:
		p := uintptr(w)
		// A stack pointer stored as uptr (MSB set): an offset from the
		// owning goroutine's stack.hi in the low 32 bits
		// (docs/design/runtime.md §4).
		if p>>63 != 0 {
			p = hi + uintptr(int64(int32(uint32(p))))
		} else {
			p = moved(p)
		}
		*(*uintptr)(unsafe.Pointer(v.UnsafeAddr())) = p
	}
	return v
}

// fromValue spells a result for the C result registers: integers extended
// to 64 bits, floats in the low bits of the float register.
func fromValue(v reflect.Value) (i, f uint64) {
	switch v.Kind() {
	case reflect.Bool:
		if v.Bool() {
			return 1, 0
		}
		return 0, 0
	case reflect.Int8, reflect.Int16, reflect.Int32, reflect.Int, reflect.Int64:
		return uint64(v.Int()), 0
	case reflect.Uint8, reflect.Uint16, reflect.Uint32, reflect.Uint, reflect.Uint64, reflect.Uintptr:
		return v.Uint(), 0
	case reflect.Float32:
		return 0, uint64(math.Float32bits(float32(v.Float())))
	case reflect.Float64:
		return 0, math.Float64bits(v.Float())
	case reflect.Ptr, reflect.UnsafePointer:
		return uint64(v.Pointer()), 0
	}
	return 0, 0
}
