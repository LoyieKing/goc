//go:build (linux && amd64) || (linux && arm64) || (darwin && arm64)

package cfunc

import (
	"math"
	"unsafe"
)

// VaList reads the variadic arguments of a C call. A function whose last
// parameter is a VaList is called from C as a variadic function:
//
//	// C: typedef int64_t (*sum_fn)(int32_t n, ...);
//	f := cfunc.New(func(n int32, va cfunc.VaList) int64 {
//		s := int64(0)
//		for i := int32(0); i < n; i++ {
//			s += va.Int()
//		}
//		return s
//	})
//
// As with C's va_arg, the caller's arguments carry no types: read each one
// with the method for its C type after the default promotions (char and
// short become int, float becomes double). A VaList is valid only during
// the call; using it after the function returns panics. It must not be
// used from another goroutine.
type VaList struct{ s *vaState }

type vaState struct {
	ints, floats [8]uint64 // the C argument registers
	ni, nf       int       // the next unread register
	// The next stack argument, relative to g.stack.hi (the stack may move
	// during the call).
	stackRel int64
	lo, hi   uintptr // g.stack when the call arrived, for pointer arguments
	done     bool
}

// newVa is not inlined, so the state is on the heap. Inlined into dispatch it
// would be on the stack, and prepare stores its address as an integer that
// does not follow when callGo's prologue moves the stack.
//
//go:noinline
func (s *sig) newVa(f *frame) *vaState {
	return &vaState{
		ints: f.ints, floats: f.floats, ni: s.vaInt, nf: s.vaFloat,
		stackRel: int64(f.stack) - int64(f.hi) + int64(s.vaStack),
		lo:       f.lo, hi: f.hi,
	}
}

// next returns the next 8-byte argument word of the integer or float class.
func (v VaList) next(float bool) uint64 {
	s := v.s
	if s == nil || s.done {
		panic("cfunc: VaList used after its call returned")
	}
	if float && s.nf < cFloatRegs {
		s.nf++
		return s.floats[s.nf-1]
	}
	if !float && s.ni < cIntRegs {
		s.ni++
		return s.ints[s.ni-1]
	}
	_, hi := stackBounds()
	w := *(*uint64)(unsafe.Pointer(uintptr(int64(hi) + s.stackRel)))
	s.stackRel += 8
	return w
}

// Int reads a long, long long or int64_t argument.
func (v VaList) Int() int64 { return int64(v.next(false)) }

// Int32 reads an int argument (or a promoted char or short).
func (v VaList) Int32() int32 { return int32(v.next(false)) }

// Uint reads an unsigned long, unsigned long long or uint64_t argument.
func (v VaList) Uint() uint64 { return v.next(false) }

// Uint32 reads an unsigned int argument.
func (v VaList) Uint32() uint32 { return uint32(v.next(false)) }

// Float reads a double argument (or a promoted float).
func (v VaList) Float() float64 { return math.Float64frombits(v.next(true)) }

// Pointer reads a pointer argument. A pointer into the C caller's stack is
// adjusted if the stack has moved since the call arrived.
func (v VaList) Pointer() unsafe.Pointer {
	s := v.s
	fromReg := s != nil && s.ni < cIntRegs
	w := uintptr(v.next(false))
	_, hi := stackBounds()
	if !fromReg && w>>63 == 0 {
		return unsafe.Pointer(w) // a stack argument: up to date (stackFix, call.go)
	}
	return unsafe.Pointer(fixPointer(w, s.lo, s.hi, hi))
}

// fixPointer is what callGo does to a pointer argument: an encoded uptr
// (MSB set: an offset from the owning goroutine's stack.hi in the low 32
// bits, docs/design/runtime.md §4) is decoded, and an address in the stack
// as it was (lo..hi) is moved to the stack as it is (hiNow).
//
//go:nosplit
func fixPointer(w, lo, hi, hiNow uintptr) uintptr {
	if w>>63 != 0 {
		return hiNow + uintptr(int64(int32(uint32(w))))
	}
	if w >= lo && w < hi {
		return w + (hiNow - hi)
	}
	return w
}
