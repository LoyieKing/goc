// Stack pointers kept as uptr in C globals, used on the owning goroutine
// (also after its stack moved) and, with the argument "cross", on another
// goroutine, which must be FATAL (crossg.c).
package main

import (
	"fmt"
	"os"
)

func cg_hold(mode int64) int64
func cg_peek() int64
func cg_explicit(moving int64) int64

//go:noinline
func grow(n int) int64 {
	var b [512]byte
	b[n&511] = byte(n)
	if n == 0 {
		return 0
	}
	return grow(n-1) + int64(b[n&511]&0)
}

// cgHandoff is called from C while cg_hold's frame holds the globals.
func cgHandoff(mode int64) int64 {
	if mode == 1 {
		done := make(chan int64)
		go func() { done <- cg_peek() }()
		return <-done
	}
	// grow(64) // move the owner's stack first
	return cg_peek()
}

func main() {
	if len(os.Args) > 1 && os.Args[1] == "cross" {
		fmt.Println("cross:", cg_hold(1))
		return
	}
	for i := 0; i < 100; i++ {
		done := make(chan int64)
		go func() { done <- cg_hold(0) }()
		if got := <-done; got != 66 {
			fmt.Printf("FAIL crossg: owner read %d, want 66\n", got)
			os.Exit(1)
		}
	}
	var moving int64
	if os.Getenv("GOC_STACK_MOVE") == "1" {
		moving = 1
	}
	if line := cg_explicit(moving); line != 0 {
		fmt.Printf("FAIL crossg: crossg.c:%d\n", line)
		os.Exit(1)
	}
	fmt.Println("PASS crossg")
}
