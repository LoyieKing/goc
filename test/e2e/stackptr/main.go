// A stack pointer passed in a stack argument stays valid when the callee
// grows the goroutine stack. Each call runs on a fresh goroutine with a
// different stack pre-fill, so the copy happens at put()'s entry.
// argkeep_*: a pointer to a Go array on the goroutine stack, passed in a
// register and used after calls that grow the stack.
package main

import (
	"fmt"
	"os"
)

func stackptr_put(k int32) int64

// noescape keeps the arrays below on the goroutine stack.
//
//go:noescape
func argkeep_loop(p *int64, n int64) int64

//go:noescape
func argkeep_press(p *int64, a, b, c, d, e, f int64) int64

// argkeepLoop and argkeepPress return "" or what went wrong. Each runs on
// its own fresh goroutine: the first grow() call grows the stack, so the
// copy happens while the pointer is live in the C frame.
func argkeepLoop() string {
	var arr [4]int64
	if s := argkeep_loop(&arr[0], 8); s != 28 {
		return fmt.Sprintf("argkeep_loop returned %d", s)
	}
	if arr != [4]int64{2, 2, 2, 2} {
		return fmt.Sprintf("argkeep_loop wrote %v", arr)
	}
	return ""
}

func argkeepPress() string {
	var q [4]int64
	// a..f = 1..6: g h i j k = 2 12 30 7 7, all eleven sum to 79;
	// grow(1) is 1, so p[2] = 80.
	r := argkeep_press(&q[0], 1, 2, 3, 4, 5, 6)
	if q[2] != 80 || r != 80+79 || q[0]|q[1]|q[3] != 0 {
		return fmt.Sprintf("argkeep_press returned %d, wrote %v", r, q)
	}
	return ""
}

//go:noinline
func pad(n int, f func()) {
	var b [64]byte
	b[n&63] = byte(n)
	if n > 0 {
		pad(n-1, f)
	} else {
		f()
	}
	_ = b[n&63]
}

func main() {
	bad := 0
	for i := 0; i < 400; i++ {
		done := make(chan int64)
		go pad(i/8, func() { done <- stackptr_put(int32(i)) })
		if got := <-done; got != 8+7 {
			if bad < 5 {
				fmt.Printf("FAIL stackptr i=%d: got %d\n", i, got)
			}
			bad++
		}
	}
	if bad != 0 {
		fmt.Printf("FAIL stackptr: %d/400 wrong\n", bad)
		os.Exit(1)
	}
	for _, f := range []func() string{argkeepLoop, argkeepPress} {
		for i := 0; i < 400; i++ {
			done := make(chan string)
			go pad(i/8, func() { done <- f() })
			if msg := <-done; msg != "" {
				if bad < 5 {
					fmt.Printf("FAIL argkeep i=%d: %s\n", i, msg)
				}
				bad++
			}
		}
	}
	if bad != 0 {
		fmt.Printf("FAIL argkeep: %d/800 wrong\n", bad)
		os.Exit(1)
	}
	fmt.Println("PASS stackptr")
}
