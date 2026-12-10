// Golden: Go closures behind C function pointers (GOC_CALLBACKS
// trampolines) and Go calling C function pointers (GOC_FNPTR_CALLER), see
// include/goc_callback.h and callback.c.
package main

import (
	"fmt"
	"os"
	"runtime"
	"sync"
	"sync/atomic"
)

func binop_cb(slot int64) uintptr
func scale_cb(slot int64) uintptr
func fill_cb(slot int64) uintptr
func tick_cb(slot int64) uintptr
func call_binop(fn uintptr, a, b int64) int64
func call_scale(fn uintptr, x float64) float64
func c_add_ptr() uintptr
func c_mul_ptr() uintptr
func lib_fold(f uintptr, n int64) int64
func lib_apply_twice(f uintptr, x float64) float64
func lib_fill_sum(f uintptr, n int64) int64
func lib_register(f uintptr) int64
func lib_fire_all() int64
func lib_reset()

// slots hands out the trampolines of one table: slot i holds the closure
// trampoline i calls.
type slots[F any] struct {
	mu   sync.RWMutex
	fns  []F
	used []bool
}

func newSlots[F any](n int) *slots[F] {
	return &slots[F]{fns: make([]F, n), used: make([]bool, n)}
}

// put stores f and returns its slot, or -1 when every slot is taken.
func (s *slots[F]) put(f F) int64 {
	s.mu.Lock()
	defer s.mu.Unlock()
	for i, u := range s.used {
		if !u {
			s.used[i], s.fns[i] = true, f
			return int64(i)
		}
	}
	return -1
}

func (s *slots[F]) get(i int64) F {
	s.mu.RLock()
	defer s.mu.RUnlock()
	return s.fns[i]
}

func (s *slots[F]) free(i int64) {
	s.mu.Lock()
	defer s.mu.Unlock()
	var zero F
	s.used[i], s.fns[i] = false, zero
}

var (
	binops = newSlots[func(a, b int64) int64](256)
	scales = newSlots[func(x float64) float64](16)
	fills  = newSlots[func(buf *[64]int64, n int64)](16)
	ticks  = newSlots[func() int64](16)
)

// The Go side of the trampolines (the go_sym of each GOC_CALLBACKS).
func binopCall(slot, a, b int64) int64             { return binops.get(slot)(a, b) }
func scaleCall(slot int64, x float64) float64      { return scales.get(slot)(x) }
func fillCall(slot int64, buf *[64]int64, n int64) { fills.get(slot)(buf, n) }
func tickCall(slot int64) int64                    { return ticks.get(slot)() }

var bad int64

func fail(format string, a ...any) {
	if atomic.AddInt64(&bad, 1) <= 10 {
		fmt.Printf("FAIL callback "+format+"\n", a...)
	}
}

func check(what string, got, want int64) {
	if got != want {
		fail("%s: got %d want %d", what, got, want)
	}
}

//go:noinline
func grow(n int) int {
	var b [512]byte
	b[n&511] = byte(n)
	if n == 0 {
		return 0
	}
	return grow(n-1) + int(b[n&511]&0)
}

func main() {
	// Go calls C function pointers.
	check("call add", call_binop(c_add_ptr(), 3, 4), 7)
	check("call mul", call_binop(c_mul_ptr(), 3, 4), 12)
	check("fold mul", lib_fold(c_mul_ptr(), 5), 120)

	// C calls Go closures through trampolines.
	k := int64(10)
	s1 := binops.put(func(a, b int64) int64 { return a + b*k })
	s2 := binops.put(func(a, b int64) int64 { return a - b })
	check("fold closure", lib_fold(binop_cb(s1), 4), 101)
	check("fold closure 2", lib_fold(binop_cb(s2), 4), -9)
	k = 100 // the closure sees the variable, not a copy
	check("fold closure k", lib_fold(binop_cb(s1), 2), 301)
	// Go -> C function pointer -> Go.
	check("call trampoline", call_binop(binop_cb(s1), 1, 2), 201)
	if binop_cb(-1) != 0 || binop_cb(256) != 0 {
		fail("out-of-range slot has a trampoline")
	}

	// Floats, and a pointer to the C caller's stack.
	sc := scales.put(func(x float64) float64 { return x*1.5 + 1 })
	if got := lib_apply_twice(scale_cb(sc), 2); got != 7 {
		fail("scale: %v", got)
	}
	if got := call_scale(scale_cb(sc), 4); got != 7 {
		fail("call_scale: %v", got)
	}
	fl := fills.put(func(buf *[64]int64, n int64) {
		grow(64) // the stack moves; buf is rewritten with it
		for i := int64(0); i < n; i++ {
			buf[i] = i * i
		}
	})
	check("fill", lib_fill_sum(fill_cb(fl), 10), 285)

	// Registered now, fired later; void parameter list.
	lib_reset()
	calls := int64(0)
	for i := int64(1); i <= 3; i++ {
		i := i
		t := ticks.put(func() int64 { calls++; return i * 100 })
		check("register", lib_register(tick_cb(t)), i-1)
	}
	check("fire", lib_fire_all(), 600)
	check("fire again", lib_fire_all(), 600)
	check("calls", calls, 6)

	// Re-entry: the closure calls C with another closure.
	inner := binops.put(func(a, b int64) int64 { return a * b })
	outer := binops.put(func(a, b int64) int64 { return a + lib_fold(binop_cb(inner), b) })
	check("nested", lib_fold(binop_cb(outer), 3), 1+1+2+6)

	// A panic in the closure unwinds through the trampoline and the C caller.
	boom := binops.put(func(a, b int64) int64 {
		if b == 3 {
			panic("boom")
		}
		return a + b
	})
	func() {
		defer func() {
			if r := recover(); r != "boom" {
				fail("panic: recovered %v", r)
			}
		}()
		lib_fold(binop_cb(boom), 5)
		fail("panic: returned")
	}()

	// Slots are freed and reused; the table is fixed-size.
	var got []int64
	for {
		s := scales.put(func(x float64) float64 { return x })
		if s < 0 {
			break
		}
		got = append(got, s)
	}
	check("scale slots", int64(len(got)), 16-1) // sc is still taken
	scales.free(got[3])
	if s := scales.put(func(x float64) float64 { return -x }); s != got[3] {
		fail("reuse: slot %d, want %d", s, got[3])
	} else if v := lib_apply_twice(scale_cb(s), 5); v != 5 {
		fail("reused slot: %v", v)
	}

	// Many goroutines, each with its own closure and trampoline.
	var wg sync.WaitGroup
	for g := int64(0); g < 64; g++ {
		wg.Add(1)
		go func(g int64) {
			defer wg.Done()
			s := binops.put(func(a, b int64) int64 {
				if b%3 == 0 {
					runtime.Gosched()
				}
				return a + b + g
			})
			if s < 0 {
				fail("goroutine %d: no slot", g)
				return
			}
			defer binops.free(s)
			for r := 0; r < 50; r++ {
				if v := lib_fold(binop_cb(s), 10); v != 1+55+10*g {
					fail("goroutine %d: %d", g, v)
					return
				}
			}
		}(g)
	}
	wg.Wait()

	if atomic.LoadInt64(&bad) != 0 {
		os.Exit(1)
	}
	fmt.Println("PASS callback")
}
