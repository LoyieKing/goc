// threads: the libc port under many goroutines. The argument is how many.
package main

import (
	"fmt"
	"os"
	"runtime"
	"strconv"
	"sync"
	"sync/atomic"
	"time"

	"github.com/LoyieKing/goc/ports/libc"
)

func t_errno(id, n int32) int32
func t_mutex(id, n int32) int32
func t_mutex_end(n int32) int32
func t_cond(id, n int32) int32
func t_cond_end(n int32) int32
func t_rwlock(id, n int32) int32
func t_rwlock_end(n int32) int32
func t_sem(id, n int32) int32
func t_sem_end(n int32) int32
func t_barrier(id, n int32) int32
func t_barrier_end(n int32) int32
func t_spin(id, n int32) int32
func t_spin_end(n int32) int32
func t_create(id, n int32) int32
func t_keys(id, n int32) int32
func t_keys_left(n int32) int32
func t_join_time(id, n int32) int32
func t_signal() int32
func t_malloc(id, n int32) int32
func t_malloc_end(n int32) int32
func t_stdio_begin(n int32) int32
func t_stdio(id, n int32) int32
func t_stdio_end(n int32) int32
func t_sort(id, n int32) int32
func t_sleep(id, n int32) int32
func t_pipe(fds *int32) int32
func t_read(fd int32) int32
func t_write(fd, c int32) int32

var failed atomic.Bool

func fail(format string, args ...any) {
	failed.Store(true)
	fmt.Printf("FAIL "+format+"\n", args...)
}

type test struct {
	name  string
	begin func(n int32) int32
	run   func(id, n int32) int32
	end   func(n int32) int32
}

func main() {
	n := int32(32)
	if len(os.Args) > 1 {
		v, err := strconv.Atoi(os.Args[1])
		if err != nil {
			panic(err)
		}
		n = int32(v)
	}
	stop := make(chan bool)
	go func() { // stack scans and allocation all the while
		for {
			select {
			case <-stop:
				return
			case <-time.After(5 * time.Millisecond):
				runtime.GC()
			}
		}
	}()
	for _, t := range []test{
		{"errno", nil, t_errno, nil},
		{"mutex", nil, t_mutex, t_mutex_end},
		{"cond", nil, t_cond, t_cond_end},
		{"rwlock", nil, t_rwlock, t_rwlock_end},
		{"sem", nil, t_sem, t_sem_end},
		{"barrier", nil, t_barrier, t_barrier_end},
		{"spin", nil, t_spin, t_spin_end},
		{"create", nil, t_create, nil},
		{"keys", nil, t_keys, keysGone},
		{"join", nil, t_join_time, nil},
		{"malloc", nil, t_malloc, t_malloc_end},
		{"stdio", t_stdio_begin, t_stdio, t_stdio_end},
		{"sort", nil, t_sort, nil},
		{"sleep", nil, t_sleep, nil},
	} {
		start := time.Now()
		if t.begin != nil {
			if r := t.begin(n); r != 0 {
				fail("%s: begin: line %d", t.name, r)
			}
		}
		var wg sync.WaitGroup
		for id := int32(0); id < n; id++ {
			wg.Add(1)
			go func(id int32) {
				defer wg.Done()
				if r := t.run(id, n); r != 0 {
					fail("%s: goroutine %d: line %d", t.name, id, r)
				}
			}(id)
		}
		wg.Wait()
		if t.end != nil {
			if r := t.end(n); r != 0 {
				fail("%s: end: line %d", t.name, r)
			}
		}
		d := time.Since(start)
		if t.name == "sleep" && d > 5*time.Second {
			fail("sleep: %v for %d goroutines that sleep 50 ms", d, n)
		}
		fmt.Printf("ok %s %v\n", t.name, d.Round(time.Millisecond))
	}
	if r := t_signal(); r != 0 {
		fail("signal: line %d", r)
	}
	blockingRead()
	close(stop)
	if !libc.Flush() {
		fail("flush")
	}
	if failed.Load() {
		os.Exit(1)
	}
	fmt.Println("PASS threads")
}

// keysGone waits for the destructors of the goroutines' values.
func keysGone(n int32) int32 {
	left := int32(0)
	for i := 0; i < 1000; i++ {
		var wg sync.WaitGroup
		for k := 0; k < 100; k++ {
			wg.Add(1)
			go func() { defer wg.Done(); t_keys_left(n) }()
		}
		wg.Wait()
		if left = t_keys_left(n); left <= 0 {
			break
		}
		time.Sleep(time.Millisecond)
	}
	return left
}

// blockingRead has a goroutine wait in C's read for another one to write.
func blockingRead() {
	var fds [2]int32
	if t_pipe(&fds[0]) != 0 {
		fail("pipe")
		return
	}
	c := make(chan int32)
	go func() { c <- t_read(fds[0]) }()
	time.Sleep(20 * time.Millisecond)
	if r := t_write(fds[1], 42); r != 1 {
		fail("write: %d", r)
	}
	if r := <-c; r != 42 {
		fail("read: %d", r)
	}
}
