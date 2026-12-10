// A stack pointer passed in a stack argument stays valid when the callee
// grows the goroutine stack. Each call runs on a fresh goroutine with a
// different stack pre-fill, so the copy happens at put()'s entry.
package main

import (
	"fmt"
	"os"
)

func stackptr_put(k int32) int64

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
	fmt.Println("PASS stackptr")
}
