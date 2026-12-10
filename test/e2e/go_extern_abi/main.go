// Golden: Go strings, slices, interfaces and structs by value through
// __go_extern stubs (go_extern_abi.c). The probe runs on the main
// goroutine and on fresh goroutines with small stacks, where xGrowBig moves
// the stack under the C caller, while another goroutine forces GCs.
package main

import (
	"fmt"
	"os"
	"runtime"
	"sync"
	"sync/atomic"
)

func abi_probe(depth int64) int64

type big struct {
	A, B int32
	D    [3]float64
	F    bool
}

type pair32 struct{ A, B int32 }

type vec2 struct{ X, Y float32 }

type vec3 struct{ X, Y, Z float64 }

type wide struct{ V [17]int64 }

type token struct{ v int64 }

var (
	greetings = [...]string{"hello", "world"}
	globalArr = [4]int64{10, 20, 30, 40}
	tok       = token{42}
)

func xStrLen(s string) int64 {
	if s != "hello, goc" {
		return -1
	}
	return int64(len(s))
}

func xStrConst(n int64) string { return greetings[n] }

func xSum(b []int64) int64 {
	var s int64
	for i := range b {
		s += b[i]
		b[i] *= 2
	}
	return s
}

// xFloatMix keeps 16 float64 values live at once, so Go's register
// allocator uses F0-F15 (d8-d15 among them) and the stub must have saved
// the C caller's copies.
func xFloatMix(k int64) int64 {
	x := float64(k)
	a0, a1, a2, a3 := x+1, x+2, x+3, x+4
	a4, a5, a6, a7 := x+5, x+6, x+7, x+8
	a8, a9, a10, a11 := x+9, x+10, x+11, x+12
	a12, a13, a14, a15 := x+13, x+14, x+15, x+16
	s := a0*a1 + a2*a3 + a4*a5 + a6*a7 + a8*a9 + a10*a11 + a12*a13 + a14*a15
	s += a0 + a1 + a2 + a3 + a4 + a5 + a6 + a7 + a8 + a9 + a10 + a11 + a12 + a13 + a14 + a15
	return int64(s)
}

func xGlobal() []int64 { return globalArr[1:4] }

func xIface() any { return &tok }

func xIfaceCheck(v any) int64 {
	t, ok := v.(*token)
	if !ok || t != &tok {
		return -1
	}
	return t.v
}

func xBig(b big, k int64) big {
	b.A += int32(k)
	b.B *= 2
	b.D[2] += 0.5
	b.F = !b.F
	return b
}

func xPair(p pair32) pair32 { return pair32{p.B, p.A + 1} }

func xVec(v vec2, s float32) vec2 { return vec2{v.X * s, v.Y * s} }

func xVec3(v vec3) vec3 { return vec3{v.Z, v.Y, v.X} }

func sum(b []int64) (s int64) {
	for _, v := range b {
		s += v
	}
	return
}

func xMany(a, b, c, d, e []int64, s string, k int64) int64 {
	return sum(a) + sum(b) + sum(c) + sum(d) + sum(e) + int64(len(s)) + k
}

func xMany2(a, b, c, d, e, f, g int64, s string) int64 {
	return (a+b+c+d+e+f+g)*int64(len(s)) + int64(len(s))
}

func xWide(seed int64) (w wide) {
	for i := range w.V {
		w.V[i] = seed + int64(i)
	}
	return
}

var grown int64 // atomic (sync/atomic types need go1.19; go.mod says 1.18)

//go:noinline
func growStack(n int64) int64 {
	var buf [512]byte
	buf[n&511] = byte(n)
	if n <= 0 {
		return int64(buf[0])
	}
	return growStack(n-1) + int64(buf[n&511])
}

func xGrowBig(b []int64, depth int64) big {
	growStack(depth)
	atomic.AddInt64(&grown, 1)
	for i := range b {
		b[i] += 100
	}
	return big{A: int32(depth), B: -7, D: [3]float64{1.5, 2.5, 3.5}, F: true}
}

func xNeg8(x int8) int8 { return -x }

func xNot(b bool) bool { return !b }

func main() {
	if got := abi_probe(64); got != 0 {
		fmt.Printf("FAIL go_extern_abi: main goroutine, line %d\n", got)
		os.Exit(1)
	}
	stop := make(chan struct{})
	go func() {
		for {
			select {
			case <-stop:
				return
			default:
				runtime.GC()
			}
		}
	}()
	var wg sync.WaitGroup
	var failed int64
	for i := 0; i < 64; i++ {
		wg.Add(1)
		go func(depth int64) {
			defer wg.Done()
			if got := abi_probe(depth); got != 0 {
				atomic.StoreInt64(&failed, got)
			}
		}(int64(i%16) * 8)
	}
	wg.Wait()
	close(stop)
	if got := atomic.LoadInt64(&failed); got != 0 {
		fmt.Printf("FAIL go_extern_abi: goroutine, line %d\n", got)
		os.Exit(1)
	}
	fmt.Printf("PASS go_extern_abi (%d grown calls)\n", atomic.LoadInt64(&grown))
}
