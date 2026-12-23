// C++20 coroutines on goroutines whose stacks move.
package main

import (
	"fmt"
	"os"
	"runtime"
	"runtime/debug"
	"sync"
)

func coro_count(n int64) int64
func coro_sum(n int64) int64
func coro_set(id int64)
func coro_make()
func coro_where() int64

func fail(format string, args ...any) {
	fmt.Printf("FAIL cxxcoro: "+format+"\n", args...)
	os.Exit(1)
}

func main() {
	var wg sync.WaitGroup
	for g := 0; g < 8; g++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			for n := int64(0); n < 40; n++ {
				total := n * (n - 1) / 2
				// i + 2 + (i + 1), for i < n
				if want := (2*total+3*n)*1000000 + total; coro_count(n) != want {
					fail("generator %d: %d, want %d", n, coro_count(n), want)
				}
			}
			if s := coro_sum(1000); s != 1000*999/2 {
				fail("tasks: %d", s)
			}
		}()
	}
	wg.Wait()

	// The stack grows with every transfer (goc makes no tail calls). With
	// GOC_STACK_MOVE each of them copies all of it: the time is quadratic.
	debug.SetMaxStack(256 << 20)
	if s := coro_sum(4000); s != 4000*3999/2 {
		fail("many tasks: %d", s)
	}
	runtime.GC()

	coro_set(1)
	coro_make()
	if w := coro_where(); w != 1 {
		fail("thread_local in a coroutine: %d", w)
	}
	done := make(chan int64)
	go func() { coro_set(2); done <- coro_where() }()
	if w := <-done; w != 2 {
		fail("thread_local in a coroutine another goroutine resumes: %d", w)
	}
	if w := coro_where(); w != 1 {
		fail("... and back: %d", w)
	}
	fmt.Println("PASS cxxcoro")
}
