// Panics and Goexit through C frames that made dynamic allocas (see
// poolpanic.c). Every round discards about 7 MiB of allocations; 600
// rounds would pass the --fast-stack-alloca pool's 1 GiB limit if the pool
// did not take dead frames' space back. Under --no-fast-stack-alloca
// the same rounds would leave about 3000 malloc blocks behind if the dead
// frames' blocks were not freed (gomalloc.go counts them).
package main

import (
	"fmt"
	"os"
	"runtime"
	"sync"
)

func pp_alloc_panic(n, v int64) int64
func pp_vla_panic(n, v int64) int64
func pp_deep(n, v int64) int64
func pp_keep(n, rounds int64) int64

const mib = 1 << 20

type boomErr int64

var goexit bool

func boom(v int64) {
	if goexit {
		runtime.Goexit()
	}
	panic(boomErr(v))
}

// recovered runs f and reports whether it panicked with boomErr(v).
func recovered(v int64, f func()) (ok bool) {
	defer func() {
		r := recover()
		ok = r == boomErr(v)
	}()
	f()
	return false
}

// recurse is called from C (pp_keep): it recovers panics from more C.
func recurse(rounds int64) int64 {
	n := int64(0)
	for i := int64(0); i < rounds; i++ {
		if recovered(i, func() { pp_alloc_panic(mib, i) }) {
			n++
		}
	}
	return n
}

func main() {
	bad := 0
	fail := func(format string, a ...any) {
		if bad < 10 {
			fmt.Printf("FAIL poolpanic "+format+"\n", a...)
		}
		bad++
	}
	for i := int64(0); i < 600; i++ {
		if !recovered(i, func() { pp_alloc_panic(mib+i, i) }) {
			fail("alloc_panic round %d: no panic", i)
		}
		if !recovered(i, func() { pp_vla_panic(mib, i) }) {
			fail("vla_panic round %d: no panic", i)
		}
		if !recovered(i, func() { pp_deep(2*mib, i) }) {
			fail("deep round %d: no panic", i)
		}
	}
	if got := pp_keep(4*mib, 100); got != 100 {
		fail("keep: %d", got)
	}
	// Goexit discards the C frames too; each goroutine runs on a g the
	// next one may reuse.
	goexit = true
	for i := int64(0); i < 100; i++ {
		var wg sync.WaitGroup
		wg.Add(1)
		go func() {
			defer wg.Done()
			pp_alloc_panic(2*mib, i)
			fail("goexit round %d: returned", i)
		}()
		wg.Wait()
	}
	goexit = false
	if got := pp_keep(4*mib, 10); got != 10 {
		fail("keep after goexit: %d", got)
	}
	// What is left: the blocks of goroutines that exited with dead frames
	// (a g keeps them until it is reused). That is usually one g, but each P
	// has its own list of free ones. A leak would leave 5 or more blocks for
	// each of the 100 rounds above.
	gs := runtime.GOMAXPROCS(0)
	if gs > 16 {
		gs = 16
	}
	if live, badFree := heapStats(); live > 16*gs || badFree != 0 {
		fail("malloc blocks: %d live, %d bad frees", live, badFree)
	}
	if bad != 0 {
		os.Exit(1)
	}
	fmt.Println("PASS poolpanic")
}
