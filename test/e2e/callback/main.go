// Golden: Go closures as plain C function pointers through cfunc, whose
// trampolines are made at run time (callback.c knows nothing about Go).
package main

import (
	"fmt"
	"os"
	"runtime"
	"sync"
	"sync/atomic"

	"github.com/LoyieKing/goc/cfunc"
)

func lib_fold(f cfunc.Func, n int64) int64
func lib_apply_twice(f cfunc.Func, x float64) float64
func lib_fill_sum(f cfunc.Func, n int64) int64
func lib_many(f cfunc.Func) int64
func lib_small(f cfunc.Func) int64
func lib_register(f cfunc.Func) int64
func lib_fire_all() int64
func lib_reset()
func c_mul_ptr() uintptr
func call_binop(f uintptr, a, b int64) int64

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
	// A closure that captures a variable, as a C function pointer.
	k := int64(10)
	add := cfunc.New(func(a, b int64) int64 { return a + b*k })
	check("fold", lib_fold(add, 4), 101)
	k = 100
	check("fold sees k", lib_fold(add, 2), 301)
	check("Go -> C -> Go", call_binop(uintptr(add), 1, 2), 201)
	check("C pointer from Go", call_binop(c_mul_ptr(), 6, 7), 42)

	sc := cfunc.New(func(x float64) float64 { return x*1.5 + 1 })
	if got := lib_apply_twice(sc, 2); got != 7 {
		fail("scale: %v", got)
	}

	// A pointer into the C caller's stack; the closure moves the stack.
	fl := cfunc.New(func(buf *[64]int64, n int64) {
		grow(64)
		for i := int64(0); i < n; i++ {
			buf[i] = i * i
		}
	})
	check("fill", lib_fill_sum(fl, 10), 285)

	many := cfunc.New(func(a int64, b float64, c int64, d float64, e int64, f float64, g int64, h float64,
		i int64, j float64, k int64, l float64, m int64, n float64, o int64, p float64,
		q int64, r float64, s int64, t float64) int64 {
		ints := a + c + e + g + i + k + m + o + q + s
		fl := b + d + f + h + j + l + n + p + r + t
		return ints*1000 + int64(fl*10)
	})
	check("many", lib_many(many), 55*1000+500)

	small := cfunc.New(func(a int8, b uint8, c int16, d uint16, e bool, f float32) int32 {
		if a != -5 || b != 250 || c != -300 || d != 65000 || !e || f != 2.5 {
			fail("small args: %d %d %d %d %v %v", a, b, c, d, e, f)
		}
		return -7
	})
	check("small result", lib_small(small), -7)

	// Registered now, called later.
	lib_reset()
	calls := int64(0)
	var ticks []cfunc.Func
	for i := int64(1); i <= 3; i++ {
		i := i
		t := cfunc.New(func() int64 { calls++; return i * 100 })
		ticks = append(ticks, t)
		check("register", lib_register(t), i-1)
	}
	check("fire", lib_fire_all(), 600)
	check("fire again", lib_fire_all(), 600)
	check("calls", calls, 6)

	// Re-entry: the closure calls C with another closure.
	mul := cfunc.New(func(a, b int64) int64 { return a * b })
	outer := cfunc.New(func(a, b int64) int64 { return a + lib_fold(mul, b) })
	check("nested", lib_fold(outer, 3), 1+1+2+6)

	// A panic unwinds through the trampoline and the C caller.
	boom := cfunc.New(func(a, b int64) int64 {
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
		lib_fold(boom, 5)
		fail("panic: returned")
	}()

	// No fixed limit: 5000 closures alive at once (several pages of
	// trampolines), then freed and reused.
	fs := make([]cfunc.Func, 5000)
	for i := range fs {
		i := int64(i)
		fs[i] = cfunc.New(func(a, b int64) int64 { return a + i })
	}
	for i, f := range fs {
		check(fmt.Sprintf("closure %d", i), lib_fold(f, 1), 1+int64(i))
	}
	for _, f := range fs {
		f.Free()
	}
	again := cfunc.New(func(a, b int64) int64 { return -a })
	check("reused", lib_fold(again, 1), -1)

	structs()

	// Many goroutines, each with its own closure.
	var wg sync.WaitGroup
	for g := int64(0); g < 64; g++ {
		wg.Add(1)
		go func(g int64) {
			defer wg.Done()
			f := cfunc.New(func(a, b int64) int64 {
				if b%3 == 0 {
					runtime.Gosched()
				}
				return a + b + g
			})
			defer f.Free()
			for r := 0; r < 50; r++ {
				if v := lib_fold(f, 10); v != 1+55+10*g {
					fail("goroutine %d: %d", g, v)
					return
				}
			}
		}(g)
	}
	wg.Wait()

	for _, f := range []cfunc.Func{add, sc, fl, many, small, mul, outer, boom, again} {
		f.Free()
	}
	for _, f := range ticks {
		f.Free()
	}
	if atomic.LoadInt64(&bad) != 0 {
		os.Exit(1)
	}
	fmt.Println("PASS callback")
}
