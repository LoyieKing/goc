// Variable-length arrays (see vla.c), on fresh goroutines so vla_deep's
// recursion grows the stack while each level holds its VLA.
package main

import (
	"fmt"
	"os"
)

func vla_sum(n int32) int64
func vla_loop(iters, size int32) int64
func vla_nested(n int32) int64
func vla_deep(depth, n int32) int64
func vla_heap_check() int64
func vla_exhaust(n int32) int64
func vla_aligned(n int32) int64

func main() {
	if len(os.Args) > 1 && os.Args[1] == "exhaust" {
		// goc FATAL uptr: alloca pool exhausted / malloc failed, then trap.
		vla_exhaust(1536 << 20) // past the 1 GiB pool limit
		fmt.Println("FAIL vla exhaust: returned")
		os.Exit(1)
	}
	bad := 0
	check := func(what string, got, want int64) {
		if got != want {
			fmt.Printf("FAIL vla %s: got %d want %d\n", what, got, want)
			bad++
		}
	}
	for _, n := range []int32{1, 7, 100, 5000} {
		w := int64(n) * int64(n-1) // sum(i) + sum(2*0.5*i)
		check(fmt.Sprintf("sum(%d)", n), vla_sum(n), w)
	}
	const iters, size = 5000, 64 << 10 // 312 MiB, every iteration at the same pool address
	same := vla_loop(iters, size)
	if same < 0 || (fastPool() && same != iters) {
		check("loop", same, iters)
	}
	for _, n := range []int32{1, 33} {
		check(fmt.Sprintf("nested(%d)", n), vla_nested(n), 2*(4*int64(n)+6)+int64(n))
	}
	for _, n := range []int32{1, 5, 300} {
		check(fmt.Sprintf("aligned(%d)", n), vla_aligned(n), 0)
	}
	for i := 0; i < 50; i++ {
		done := make(chan int64)
		go func() { done <- vla_deep(int32(20+i), 64) }()
		d := int64(20 + i + 1)
		check(fmt.Sprintf("deep(%d)", 20+i), <-done, d*64*63/2)
	}
	// malloc build: every block freed, newest first (heap.c).
	check("heap blocks live after return", vla_heap_check(), 0)
	if bad != 0 {
		os.Exit(1)
	}
	fmt.Println("PASS vla")
}

// fastPool reports a --fast-stack-alloca build: VLA_POOL=1 in the
// environment (test/e2e/run.sh sets it). Every loop iteration then reuses
// the first one's address.
func fastPool() bool { return os.Getenv("VLA_POOL") == "1" }
