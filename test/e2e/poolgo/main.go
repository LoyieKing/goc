// Many goroutines in C code with dynamic allocas at once (poolgo.c), each
// on its own pool; then many short-lived ones, so pools are given back and
// reused; then goroutines that exit holding a pool after a panic.
package main

import (
	"fmt"
	"os"
	"runtime"
	"sync"
	"sync/atomic"
)

func pg_work(id, depth, n int64) int64
func pg_panic(id, n int64) int64

var sink []byte

// pgYield is called from C between allocating and checking.
func pgYield(id, depth int64) int64 {
	runtime.Gosched()
	if (id+depth)%5 == 0 {
		sink = make([]byte, 4096)
	}
	if (id+depth)%13 == 0 {
		return grow(64)
	}
	if id == 0 && depth == 0 {
		runtime.GC()
	}
	return 0
}

//go:noinline
func grow(n int) int64 {
	var b [256]byte
	b[n&255] = byte(n)
	if n == 0 {
		return 0
	}
	return grow(n-1) + int64(b[n&255]&0)
}

type boomErr int64

func pgBoom(v int64) { panic(boomErr(v)) }

func main() {
	var bad int64 // atomic.Int64 is go1.19+
	fail := func(format string, a ...any) {
		if atomic.AddInt64(&bad, 1) <= 10 {
			fmt.Printf("FAIL poolgo "+format+"\n", a...)
		}
	}

	// 1. Concurrent: 64 goroutines, each 20 rounds of a 12-deep C recursion.
	var wg sync.WaitGroup
	for id := int64(1); id <= 64; id++ {
		wg.Add(1)
		go func(id int64) {
			defer wg.Done()
			for r := int64(0); r < 20; r++ {
				if n := pg_work(id, 12, 32+r); n != 0 {
					fail("concurrent id=%d round=%d: %d corrupted words", id, r, n)
					return
				}
			}
		}(id)
	}
	wg.Wait()

	// 2. Short-lived: 20000 goroutines, at most 64 at a time. Each gives its
	// pool back when its outermost C frame returns, so they share a few
	// table entries instead of taking 20000.
	sem := make(chan struct{}, 64)
	for id := int64(0); id < 20000; id++ {
		sem <- struct{}{}
		wg.Add(1)
		go func(id int64) {
			defer func() { <-sem; wg.Done() }()
			if n := pg_work(id, 2, 8); n != 0 {
				fail("short id=%d: %d corrupted words", id, n)
			}
		}(id)
	}
	wg.Wait()

	// 3. Panics: goroutines exit right after a panic through C left a block on
	// their pool. A new goroutine on a reused g inherits that pool.
	for round := 0; round < 50; round++ {
		for id := int64(0); id < 64; id++ {
			wg.Add(1)
			go func(id int64) {
				defer wg.Done()
				defer func() {
					if r := recover(); r != boomErr(id) {
						fail("panic id=%d: recovered %v", id, r)
					}
				}()
				pg_panic(id, 1024)
			}(id)
		}
		wg.Wait()
		for id := int64(0); id < 64; id++ {
			wg.Add(1)
			go func(id int64) {
				defer wg.Done()
				if n := pg_work(id, 3, 16); n != 0 {
					fail("after panic id=%d: %d corrupted words", id, n)
				}
			}(id)
		}
		wg.Wait()
	}

	if atomic.LoadInt64(&bad) != 0 {
		os.Exit(1)
	}
	fmt.Println("PASS poolgo")
}
