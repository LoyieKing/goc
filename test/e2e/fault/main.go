// Hardware faults in C (docs/language.md §8.6). Every case faults on a
// nil pointer, recovers the runtime error in Go, and carries on: more C
// calls, stack growth and a GC must still work afterwards. "crash" lets a
// nil dereference go unrecovered (exit 2, a traceback through the C
// function); "wild" faults at an address that is not nil (fatal, as in Go).
package main

import (
	"fmt"
	"os"
	"runtime"
	"strings"
	"sync"
	"unsafe"
)

func f_leaf(p unsafe.Pointer) int64
func f_store(p unsafe.Pointer, v int64)
func f_leaf_frame(p unsafe.Pointer, n int64) int64
func f_leaf_regs(p unsafe.Pointer, n int64) int64
func f_nonleaf(p unsafe.Pointer, n int64) int64
func f_nested(p unsafe.Pointer, n int64) int64
func f_walk(n unsafe.Pointer, steps int64) int64
func f_ok(n int64) int64

type node struct {
	next *node
	v    int64
}

func grow(n int64) int64 {
	var b [128]byte
	b[n&127] = 1
	if n == 0 {
		return 1
	}
	return grow(n-1) + int64(b[n&127]&0)
}

// fault runs f and returns "" when it panicked with Go's nil dereference
// runtime error.
func fault(f func()) (msg string) {
	defer func() {
		r := recover()
		e, ok := r.(runtime.Error)
		switch {
		case r == nil:
			msg = "no panic"
		case !ok:
			msg = fmt.Sprintf("not a runtime.Error: %v", r)
		case !strings.Contains(e.Error(), "nil pointer dereference"):
			msg = "wrong error: " + e.Error()
		}
	}()
	f()
	return
}

var list = &node{v: 1, next: &node{v: 2, next: &node{v: 3}}}

var cases = []struct {
	name string
	f    func(d int64)
}{
	{"leaf", func(int64) { f_leaf(nil) }},
	{"store", func(int64) { f_store(nil, 7) }},
	{"leaf_frame", func(d int64) { f_leaf_frame(nil, d) }},
	{"leaf_regs", func(d int64) { f_leaf_regs(nil, d) }},
	{"nonleaf", func(d int64) { f_nonleaf(nil, d) }},
	{"nested", func(d int64) { f_nested(nil, d) }},
	{"walk", func(int64) { f_walk(unsafe.Pointer(list), 5) }},
}

func main() {
	if len(os.Args) > 1 {
		switch os.Args[1] {
		case "crash":
			f_nested(nil, 3)
		case "wild":
			f_leaf(unsafe.Pointer(uintptr(0xdead0000)))
		}
		return
	}
	bad := 0
	report := func(format string, a ...any) {
		if bad < 10 {
			fmt.Printf("FAIL fault "+format+"\n", a...)
		}
		bad++
	}
	// Each case on fresh goroutines at several depths, eight at a time.
	for _, c := range cases {
		var wg sync.WaitGroup
		var mu sync.Mutex
		for g := 0; g < 8; g++ {
			wg.Add(1)
			go func(g int) {
				defer wg.Done()
				for d := int64(1 + g); d < 60; d += 9 {
					if m := fault(func() { c.f(d) }); m != "" {
						mu.Lock()
						report("%s depth=%d: %s", c.name, d, m)
						mu.Unlock()
					}
					if got := f_ok(d); got != d+1 {
						mu.Lock()
						report("%s: C after the fault returned %d", c.name, got)
						mu.Unlock()
					}
				}
			}(g)
		}
		wg.Wait()
		runtime.GC()
	}
	if bad != 0 {
		os.Exit(1)
	}
	fmt.Println("PASS fault")
}
