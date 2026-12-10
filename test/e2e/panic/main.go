// A Go panic raised under C frames, recovered by an outer Go frame
// (docs/language.md §8.6): on the main goroutine and on 16 goroutines,
// with the stack grown by the deferred function while the C frames are
// still on it, and runtime.Goexit through C. With an argument, the panic
// is not recovered and the program must die with a traceback through C.
package main

import (
	"fmt"
	"os"
	"runtime"
	"sync"
	"sync/atomic"
)

// unwound counts the panics and Goexits that left a through_c frame.
var unwound int64

func through_c(n int64) int64
func through_c2(n int64) int64
func pnc_abandoned() int64

// boom adds 100 to *slot (a C local), or panics when n%3 == 0, or calls
// runtime.Goexit when n%3 == 1 and goexit is set.
func boom(n int64, slot *int64) int64 {
	if n%3 == 0 {
		grow(int64(n % 64))
		panic(fmt.Sprintf("boom %d", n))
	}
	if n%3 == 1 && goexit {
		runtime.Goexit()
	}
	*slot += 100
	return n
}

var goexit bool

func grow(n int64) int64 {
	var buf [256]byte
	buf[n&255] = byte(n)
	if n == 0 {
		return int64(buf[0])
	}
	return grow(n-1) + int64(buf[n&255])
}

// call runs f(n) and returns its result or the recovered panic value.
func call(f func(int64) int64, n int64) (r int64, err any) {
	defer func() {
		// Grow the stack while the panicking C frames are still on it.
		grow(200)
		err = recover()
	}()
	return f(n), nil
}

func check(f func(int64) int64, n int64, extra int64) string {
	r, err := call(f, n)
	if n%3 == 0 {
		atomic.AddInt64(&unwound, 1)
		if err != fmt.Sprintf("boom %d", n) {
			return fmt.Sprintf("n=%d: recovered %v", n, err)
		}
		return ""
	}
	if err != nil {
		return fmt.Sprintf("n=%d: unexpected panic %v", n, err)
	}
	// boom returns n and adds 100 to local[n&7] = n + (n&7).
	if want := n + n + (n & 7) + 100 + extra; r != want {
		return fmt.Sprintf("n=%d: result %d, want %d", n, r, want)
	}
	return ""
}

func run(n int64) string {
	if s := check(through_c, n, 0); s != "" {
		return s
	}
	pad := []int64{1, 2, 3, n}[n&3] + 1
	return check(through_c2, n, pad)
}

func fail(s string) {
	fmt.Println("FAIL panic:", s)
	os.Exit(1)
}

func main() {
	if len(os.Args) > 1 {
		through_c2(3) // not recovered
		return
	}
	for n := int64(0); n < 600; n++ {
		if s := run(n); s != "" {
			fail(s)
		}
		if n%50 == 0 {
			runtime.GC()
		}
	}
	var wg sync.WaitGroup
	errs := make(chan string, 16)
	for g := 0; g < 16; g++ {
		wg.Add(1)
		go func(g int) {
			defer wg.Done()
			for n := int64(g); n < 300; n++ {
				if s := run(n); s != "" {
					errs <- s
					return
				}
			}
		}(g)
	}
	wg.Wait()
	close(errs)
	for s := range errs {
		fail(s)
	}
	// runtime.Goexit through C: the goroutine's deferred calls run and the
	// C frames are abandoned.
	goexit = true
	exited := 0
	for n := int64(1); n < 100; n += 3 {
		done := make(chan bool)
		go func() {
			defer func() { atomic.AddInt64(&unwound, 1); done <- true }()
			through_c2(n)
			fail("Goexit returned")
		}()
		if <-done {
			exited++
		}
	}
	goexit = false
	// Each panic or Goexit abandoned exactly one through_c frame.
	if a, u := pnc_abandoned(), atomic.LoadInt64(&unwound); a != u || u == 0 {
		fail(fmt.Sprintf("%d through_c frames abandoned, %d unwound", a, u))
	}
	fmt.Printf("PASS panic (%d Goexit)\n", exited)
}
