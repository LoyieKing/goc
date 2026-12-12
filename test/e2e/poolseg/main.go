// The segmented --fast-stack-alloca pool (see poolseg.c). Arguments:
//
//	(none)   every check; PASS poolseg
//	exhaust  more than the pool limit: goc FATAL, never returns
package main

import (
	"fmt"
	"os"
	"runtime"
	"strconv"
	"strings"
	"sync"
)

func ps_deep(depth, n int64) int64
func ps_boundary(hold, n, rounds int64) int64
func ps_span(n int64) int64
func ps_rounds(hold, n, rounds int64) int64
func ps_deep_panic(depth, n, v int64) int64
func ps_keep(n, rounds int64) int64

const mib = 1 << 20

type boomErr int64

var goexit bool

func boom(v int64) {
	if goexit {
		runtime.Goexit()
	}
	panic(boomErr(v))
}

func recovered(v int64, f func()) (ok bool) {
	defer func() { ok = recover() == boomErr(v) }()
	f()
	return false
}

// recurse is called from C (ps_keep).
func recurse(rounds int64) int64 {
	n := int64(0)
	for i := int64(0); i < rounds; i++ {
		if recovered(i, func() { ps_deep_panic(20, mib, i) }) {
			n++
		}
	}
	return n
}

// rss is the resident set in bytes (linux only; 0 elsewhere).
func rss() int64 {
	b, err := os.ReadFile("/proc/self/statm")
	if err != nil {
		return 0
	}
	f := strings.Fields(string(b))
	pages, _ := strconv.ParseInt(f[1], 10, 64)
	return pages * int64(os.Getpagesize())
}

func main() {
	if len(os.Args) > 1 && os.Args[1] == "exhaust" {
		// 2000 MiB of frames: past the limit (1 GiB, or --shadow-stack-max).
		ps_deep(2000, mib)
		fmt.Println("FAIL poolseg exhaust: returned")
		os.Exit(1)
	}
	bad := 0
	fail := func(format string, a ...any) {
		if bad < 10 {
			fmt.Printf("FAIL poolseg "+format+"\n", a...)
		}
		bad++
	}

	before := rss()
	// 400 MiB: segments of 16, 32, 64, 128 and 256 MiB.
	if got := ps_deep(399, mib); got != 400 {
		fail("deep: %d", got)
	}
	// The C stack is empty again: the pool went back to its first segment
	// and returned the rest (trimPool).
	if after := rss(); before != 0 && after-before > 64*mib {
		fail("rss after deep: %d MiB more than before", (after-before)/mib)
	}
	if got := ps_boundary(15*mib+mib/2, mib, 2000); got != 2001 {
		fail("boundary: %d", got)
	}
	if got := ps_span(12 * mib); got != 3 {
		fail("span: %d", got)
	}
	// 400 rounds of 4 MiB would be 1.6 GiB if restores did not pop.
	if got := ps_rounds(15*mib, 4*mib, 400); got != 401 {
		fail("rounds: %d", got)
	}
	// 40 rounds of 41 MiB of dead frames would also pass the limit.
	for i := int64(0); i < 40; i++ {
		if !recovered(i, func() { ps_deep_panic(40, mib, i) }) {
			fail("deep_panic round %d: no panic", i)
		}
	}
	if got := ps_keep(20*mib, 30); got != 31 {
		fail("keep: %d", got)
	}
	goexit = true
	for i := int64(0); i < 20; i++ {
		var wg sync.WaitGroup
		wg.Add(1)
		go func() {
			defer wg.Done()
			ps_deep_panic(30, mib, i)
			fail("goexit round %d: returned", i)
		}()
		wg.Wait()
	}
	goexit = false
	if got := ps_deep(99, mib); got != 100 {
		fail("deep after panics: %d", got)
	}
	if bad != 0 {
		os.Exit(1)
	}
	fmt.Println("PASS poolseg")
}
