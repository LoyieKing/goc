// Golden: C → Go via a __go_extern stub whose Go callee allocates, runs
// runtime.GC, and grows and shrinks the goroutine stack, with C frames
// holding stack pointers below it. Several goroutines run it at once so
// collections overlap C frames on other stacks.
package main

import (
	"fmt"
	"os"
	"runtime"
	"sync"
)

// gcprobe is C. noescape keeps the caller's array on the goroutine stack.
//
//go:noescape
func gcprobe(out *int64, rounds int64) int64

func gcprobe_moves() int64

var sink []byte

// go_extern_churn is imported by C with __go_extern.
func go_extern_churn(n int64) int64 {
	for i := 0; i < 64; i++ {
		sink = make([]byte, 1024)
	}
	if n%4 == 0 {
		runtime.GC()
	}
	if n%2 == 0 {
		// Grow the stack well past what the C frames need, so a later
		// collection shrinks it again while gcprobe is still live.
		return deep(48) - deep(48) + n
	}
	return n
}

//go:noinline
func deep(n int) int64 {
	var buf [512]byte
	buf[n&511] = byte(n)
	if n == 0 {
		return int64(buf[0])
	}
	return int64(buf[n&511]) + deep(n-1)
}

func run(rounds int64) string {
	var out [4]int64
	got := gcprobe(&out[0], rounds)
	want := rounds*(rounds-1)/2 + 3 + rounds
	if got != want {
		return fmt.Sprintf("gcprobe returned %d, want %d", got, want)
	}
	for i, v := range out {
		if v != rounds/4 {
			return fmt.Sprintf("out[%d] = %d, want %d", i, v, rounds/4)
		}
	}
	return ""
}

func main() {
	const workers, rounds = 8, 64
	var wg sync.WaitGroup
	errs := make([]string, workers)
	for w := 0; w < workers; w++ {
		wg.Add(1)
		go func(w int) {
			defer wg.Done()
			for i := 0; i < 4 && errs[w] == ""; i++ {
				errs[w] = run(rounds)
			}
		}(w)
	}
	wg.Wait()
	bad := false
	for w, e := range errs {
		if e != "" {
			fmt.Printf("FAIL go_extern_gc worker %d: %s\n", w, e)
			bad = true
		}
	}
	// The test is only worth something if the stack moved under gcprobe.
	if gcprobe_moves() == 0 {
		fmt.Println("FAIL go_extern_gc: the stack never moved under gcprobe")
		bad = true
	}
	if bad {
		os.Exit(1)
	}
	fmt.Printf("go_extern_gc: %d stack moves under gcprobe\n", gcprobe_moves())
	fmt.Println("PASS go_extern_gc")
}
