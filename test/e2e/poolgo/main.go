// Many goroutines in C code with dynamic allocas at once (poolgo.c), each
// on its own pool (or malloc chain); then many short-lived ones, so table
// entries are given back and reused; then goroutines that exit holding an
// entry after a panic. POOLGO_HOLD=N also holds N goroutines in C at once:
// more than 16384 fill the table's first chunk and make it grow.
// (run.sh sets it for the malloc build only: a pool's first segment is
// 16 MiB of address space each.)
package main

import (
	"fmt"
	"os"
	"runtime"
	"strconv"
	"sync"
	"sync/atomic"
)

func pg_work(id, depth, n int64) int64
func pg_panic(id, n int64) int64
func pg_hold(id, n int64) int64

// pgWait blocks until holdWant goroutines are in it.
var (
	holdMu   sync.Mutex
	holdCond = sync.NewCond(&holdMu)
	holdIn   int
	holdWant int
)

func pgWait() {
	holdMu.Lock()
	holdIn++
	if holdIn == holdWant {
		holdCond.Broadcast()
	}
	for holdIn < holdWant {
		holdCond.Wait()
	}
	holdMu.Unlock()
}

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

	// 2b. Empty and full again: 1000 goroutines whose pools empty after each
	// call. A goroutine marks the entry it gives back with its own g and
	// takes it again without a search unless another one, whose g hashes to
	// the same slot, was faster. POOLGO_ROUNDS=N makes it longer.
	rounds := 30
	if n, _ := strconv.Atoi(os.Getenv("POOLGO_ROUNDS")); n > 0 {
		rounds = n
	}
	for id := int64(0); id < 1000; id++ {
		wg.Add(1)
		go func(id int64) {
			defer wg.Done()
			for r := 0; r < rounds; r++ {
				if n := pg_work(id, 1, 4); n != 0 {
					fail("again id=%d round=%d: %d corrupted words", id, r, n)
					return
				}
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

	// 4. Held: POOLGO_HOLD goroutines in C at once, each with an entry.
	if n, _ := strconv.Atoi(os.Getenv("POOLGO_HOLD")); n > 0 {
		holdWant = n
		for id := int64(0); id < int64(n); id++ {
			wg.Add(1)
			go func(id int64) {
				defer wg.Done()
				if c := pg_hold(id, 4); c != 0 {
					fail("hold id=%d: %d corrupted words", id, c)
				}
			}(id)
		}
		wg.Wait()
	}

	// Under --no-fast-stack-alloca: phase 3 left 50*64 = 3200 dead blocks.
	// What stays is at most one per g that exited after a panic and was not
	// reused since, or was reused but kept the block (its frame's stale
	// scope word, see frameDead): about 300 here, bounded by the number of
	// g's, not the number of panics.
	if live, badFree := heapStats(); live > 1000 || badFree != 0 {
		fail("malloc blocks: %d live, %d bad frees", live, badFree)
	}

	if atomic.LoadInt64(&bad) != 0 {
		os.Exit(1)
	}
	fmt.Println("PASS poolgo")
}
