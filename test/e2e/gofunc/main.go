// Golden: Go func values as gofunc(F) in C. C calls them like function
// pointers; goc routes each call through a stub that puts the value in Go's
// closure context register.
package main

import (
	"fmt"
	"os"
	"runtime"
	"sync"
	"sync/atomic"
)

func lib_fold(f func(a, b int64) int64, n int64) int64
func lib_twice(f func(float64) float64, x float64) float64
func lib_many(f func(a int64, b float64, c int64, d float64, e int64, f float64, g int64, h float64,
	i int64, j float64, k int64, l float64, m int64, n float64, o int64, p float64,
	q int64, r float64, s int64, t float64) int64) int64
func lib_small(f func(int8, uint8, int16, uint16, bool, float32) int32) int64
func lib_count(p func(int64) bool, n int64) int64
func lib_fill_sum(f func(buf *[32]int64, n int64), n int64) int64
func lib_gc(f func(a, b int64) int64, gc func()) int64
func lib_struct(o *ops) int64
func lib_made(k int64) int64
func lib_nested(outer func(a, b int64) int64, n int64) int64
func lib_pair(f func(p pair, k int64) pair) int64
func lib_vec(f func(a, b vec2) vec2) float64
func lib_big(f func(b big, k int64) big) int64
func lib_mixed(f func(m mixed) mixed) int64
func lib_str(f func(s string, xs []int64) int64) int64
func lib_strret(f func(n int64) string) int64
func lib_iface(mk func(n int64) any, use func(v any) int64) int64
func lib_typedef(f func(a, b int64) int64) int64

// C's structs.
type pair struct{ a, b int32 }
type vec2 struct{ x, y float64 }
type big struct{ a, b, c int64 }
type mixed struct {
	tag int8
	v   float64
	n   int32
}

var strs = []string{"", "a", "ab", "abc"}

// ops is C's struct ops, in Go memory.
type ops struct {
	add func(a, b int64) int64
	k   int64
}

func makeAdder(k int64) func(a, b int64) int64 {
	return func(a, b int64) int64 { return a + b + k }
}

type counter struct{ base int64 }

func (c *counter) add(a, b int64) int64 { return c.base + a + b }

func plainMul(a, b int64) int64 { return a * b }

var bad int64

func fail(format string, a ...any) {
	if atomic.AddInt64(&bad, 1) <= 10 {
		fmt.Printf("FAIL gofunc "+format+"\n", a...)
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
	// A closure that captures a variable.
	k := int64(10)
	add := func(a, b int64) int64 { return a + b*k }
	check("fold", lib_fold(add, 4), 101)
	k = 100
	check("fold sees k", lib_fold(add, 2), 301)

	// A plain function and a method value.
	check("plain", lib_fold(plainMul, 5), 120)
	c := &counter{base: 1000}
	check("method", lib_fold(c.add, 1), 1002)

	if got := lib_twice(func(x float64) float64 { return x*1.5 + 1 }, 2); got != 7 {
		fail("twice: %v", got)
	}

	// Ten integers and ten doubles: some on the stack on both sides.
	check("many", lib_many(func(a int64, b float64, c int64, d float64, e int64, f float64, g int64, h float64,
		i int64, j float64, k int64, l float64, m int64, n float64, o int64, p float64,
		q int64, r float64, s int64, t float64) int64 {
		ints := a + c + e + g + i + k + m + o + q + s
		fl := b + d + f + h + j + l + n + p + r + t
		return ints*1000 + int64(fl*10)
	}), 55*1000+500)

	check("small", lib_small(func(a int8, b uint8, c int16, d uint16, e bool, f float32) int32 {
		if a != -5 || b != 250 || c != -300 || d != 65000 || !e || f != 2.5 {
			fail("small args: %d %d %d %d %v %v", a, b, c, d, e, f)
		}
		return -7
	}), -7)

	check("bool result", lib_count(func(i int64) bool { return i%3 == 0 }, 10), 4)

	// A pointer into the C caller's stack; the closure moves the stack.
	check("fill", lib_fill_sum(func(buf *[32]int64, n int64) {
		grow(64)
		for i := int64(0); i < n; i++ {
			buf[i] = i * i
		}
	}, 10), 285)

	// C holds the closure across a collection.
	base := int64(7)
	check("gc", lib_gc(func(a, b int64) int64 { return a + b + base }, func() {
		runtime.GC()
		_ = make([]byte, 1<<20)
		runtime.GC()
	}), 3+7+7+7)

	check("struct", lib_struct(&ops{add: func(a, b int64) int64 { return a*10 + b }, k: 4}), 41)
	check("returned by Go", lib_made(100), 103)

	// Re-entry: Go -> C -> Go -> C -> Go.
	mul := func(a, b int64) int64 { return a * b }
	check("nested", lib_nested(func(a, b int64) int64 { return a + lib_fold(mul, b) }, 3), 1+1+2+6)

	// Structs by value, strings, slices, interfaces.
	check("pair", lib_pair(func(p pair, k int64) pair { return pair{p.a + int32(k), p.b * int32(k)} }), 13*100+40)
	if got := lib_vec(func(a, b vec2) vec2 { return vec2{a.x + b.x, a.y * b.y} }); got != 4500+8.5 {
		fail("vec: %v", got)
	}
	check("big", lib_big(func(b big, k int64) big { return big{b.a + k, b.b + k, b.c + k} }), 101+1020+10300)
	check("mixed", lib_mixed(func(m mixed) mixed { return mixed{m.tag * 2, m.v * 2, m.n + 1} }), -60000+500+8)
	check("string and slice", lib_str(func(s string, xs []int64) int64 {
		grow(32) // moves the stack under the slice
		if s != "hello" || len(xs) != 3 || cap(xs) != 3 {
			fail("str args: %q %v", s, xs)
		}
		return int64(len(s))*1000 + xs[0] + xs[1]*10 + xs[2]*100
	}), 5000+5+60+700)
	check("string result", lib_strret(func(n int64) string { return strs[n] }), ('a'+'b'+'c')*100+3)
	check("interface", lib_iface(func(n int64) any { return &counter{base: n} },
		func(v any) int64 { return v.(*counter).base * 2 }), 42)
	check("typedef", lib_typedef(func(a, b int64) int64 { return a * b }), 6)

	// A panic unwinds through the stub and the C caller.
	func() {
		defer func() {
			if r := recover(); r != "boom" {
				fail("panic: recovered %v", r)
			}
		}()
		lib_fold(func(a, b int64) int64 {
			if b == 3 {
				panic("boom")
			}
			return a + b
		}, 5)
		fail("panic: returned")
	}()

	// Many goroutines, each with its own closure.
	var wg sync.WaitGroup
	for g := int64(0); g < 64; g++ {
		wg.Add(1)
		go func(g int64) {
			defer wg.Done()
			for r := 0; r < 50; r++ {
				v := lib_fold(func(a, b int64) int64 {
					if b%3 == 0 {
						runtime.Gosched()
					}
					return a + b + g
				}, 10)
				if v != 1+55+10*g {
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
	fmt.Println("PASS gofunc")
}
