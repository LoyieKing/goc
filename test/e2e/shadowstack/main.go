// The shadow stack (shadowstack.c, docs/design/shadow-stack.md): addresses
// of C locals that escape are stable and valid on every goroutine while
// their frame lives, and panics through such frames do not leak the pool.
package main

import (
	"fmt"
	"os"
)

func ss_hold(mode int64) int64
func ss_peek() int64
func ss_same() int64
func ss_panic_frame(v int64) int64
func ss_deep(n int64) int64
func ss_nested(v int64) int64
func ss_huge(depth, v int64) int64
func ss_walk(depth int64) int64
func ss_walk_empty() int64
func ss_loop_frame(n int64) int64
func ss_loop_param(n int64) int64

//go:noinline
func grow(n int) int64 {
	var b [512]byte
	b[n&511] = byte(n)
	if n == 0 {
		return 0
	}
	return grow(n-1) + int64(b[n&511]&0)
}

// ssHandoff is called from C while ss_hold's (or ss_deep's) frame is live.
func ssHandoff(mode int64) int64 {
	if mode >= 100 {
		grow(16)
		return ss_deep(mode - 101)
	}
	grow(64) // move the owner's stack
	if ss_same() != 1 {
		return -2
	}
	if mode == 1 {
		done := make(chan int64)
		go func() {
			grow(32)
			done <- ss_peek()
		}()
		return <-done
	}
	return ss_peek()
}

type boomErr int64

func ssBoom(v int64) { panic(boomErr(v)) }

func recovered(v int64) (ok bool) {
	defer func() { ok = recover() == boomErr(v) }()
	ss_panic_frame(v)
	return false
}

func main() {
	bad := false
	fail := func(format string, a ...any) {
		fmt.Printf("FAIL shadowstack "+format+"\n", a...)
		bad = true
	}
	// Owner and cross-goroutine: 22 + 100 + 103.
	for mode := int64(0); mode < 2; mode++ {
		for i := 0; i < 50; i++ {
			done := make(chan int64)
			go func() { done <- ss_hold(mode) }()
			if got := <-done; got != 225 {
				fail("mode %d round %d: ss_hold = %d, want 225", mode, i, got)
				break
			}
		}
	}
	for i := int64(0); i < 1200; i++ {
		if !recovered(i) {
			fail("round %d: no panic", i)
			break
		}
	}
	if got := ss_deep(40); got != 820 {
		fail("ss_deep(40) = %d, want 820", got)
	}
	// 4 * ((v+1) + (v+2)) + v
	if got := ss_nested(5); got != 4*(6+7)+5 {
		fail("ss_nested(5) = %d, want %d", got, 4*(6+7)+5)
	}
	if got := ss_loop_frame(10); got != 45*1000+10 {
		fail("ss_loop_frame(10) = %d, want %d", got, 45*1000+10)
	}
	if got := ss_loop_param(3); got != (101+102+103)*1000+100 {
		fail("ss_loop_param(3) = %d, want %d", got, (101+102+103)*1000+100)
	}
	for i := int64(0); i < 20; i++ {
		if got := ss_huge(2, i); got != 3*(2*i)+3*7 {
			fail("ss_huge(2, %d) = %d, want %d", i, got, 3*(2*i)+3*7)
			break
		}
	}
	for i := 0; i < 3; i++ {
		done := make(chan [3]int64)
		go func() { done <- [3]int64{ss_walk_empty(), ss_walk(0), ss_walk_empty()} }()
		if got := <-done; got != [3]int64{1, 1, 1} {
			fail("ss_walk_empty, ss_walk, ss_walk_empty = %v, want 1 1 1", got)
		}
	}
	if bad {
		os.Exit(1)
	}
	fmt.Println("PASS shadowstack")
}
