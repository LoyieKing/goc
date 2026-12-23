// Function-local statics: many goroutines arrive while one initialises.
package main

import (
	"fmt"
	"os"
	"os/exec"
	"runtime"
	"strings"
	"sync"
	"sync/atomic"
	"time"
)

func guard_get(which int64) int64
func guard_made() int64
func guard_recurse(n int64) int64

func pause(ms int64) { time.Sleep(time.Duration(ms) * time.Millisecond) }

func fail(format string, args ...any) {
	fmt.Printf("FAIL cxxguard: "+format+"\n", args...)
	os.Exit(1)
}

func main() {
	if len(os.Args) > 1 {
		guard_recurse(1)
		return
	}
	// A goroutine that must keep running while the others wait: with
	// GOMAXPROCS=1 it does only if they do not hold the thread.
	var ticks, stop int64
	ticker := make(chan bool)
	go func() {
		for atomic.LoadInt64(&stop) == 0 {
			ticks++
			time.Sleep(time.Millisecond)
		}
		close(ticker)
	}()
	threads := runtime.NumGoroutine()
	var wg sync.WaitGroup
	start := make(chan bool)
	for i := int64(0); i < 400; i++ {
		i := i
		wg.Add(1)
		go func() {
			defer wg.Done()
			<-start
			if guard_get(i%4) != 1 {
				fail("goroutine %d saw an unfinished object", i)
			}
		}()
	}
	close(start)
	wg.Wait()
	atomic.StoreInt64(&stop, 1)
	<-ticker
	if n := guard_made(); n != 5 {
		fail("%d initialisations, want 5", n)
	}
	if ticks < 5 {
		fail("the goroutines that waited kept the others from running: %d ticks", ticks)
	}
	if n := runtime.NumGoroutine(); n > threads {
		fail("%d goroutines left", n)
	}

	out, err := again("recurse").CombinedOutput()
	if err == nil || !strings.Contains(string(out), "a function-local static is used by its own initialiser") {
		fail("recursion: %v\n%s", err, out)
	}
	fmt.Println("PASS cxxguard")
}

// again is this program run with another argument, by GOC_RUNNER (qemu) if set.
func again(arg string) *exec.Cmd {
	if r := os.Getenv("GOC_RUNNER"); r != "" {
		return exec.Command(r, os.Args[0], arg)
	}
	return exec.Command(os.Args[0], arg)
}
