// C++ language features called from Go, while other goroutines run and the
// stack keeps growing and moving under the C++ frames.
package main

import (
	"fmt"
	"os"
	"sync"

	"goc.local/e2e/cxx/lib"
)

func cxx_run(seed int64) int64
func cxx_name(test int64) *byte
func cxx_shared() uintptr
func cxx_bump() int64
func cxx_vtable(n int64) int64
func plain_c(x int64) int64

func fail(format string, args ...any) {
	fmt.Printf("FAIL cxx: "+format+"\n", args...)
	os.Exit(1)
}

func cstr(p *byte) string { return lib.GoString(p) }

func main() {
	var wg sync.WaitGroup
	for g := int64(0); g < 16; g++ {
		g := g
		wg.Add(1)
		go func() {
			defer wg.Done()
			for i := int64(0); i < 50; i++ {
				if r := cxx_run(g*1000 + i); r != 0 {
					fail("seed %d: test %s failed at line %d", g*1000+i, cstr(cxx_name(r>>32)), r&0xffffffff)
				}
			}
		}()
	}
	wg.Wait()

	// One copy per program of what several files and packages define: an
	// inline variable, a template's static member, a function-local static of
	// an inline function, a vtable.
	if a, b := cxx_shared(), lib.Shared(); a != b {
		fail("inline variable at %#x here and %#x in lib", a, b)
	}
	if a, b := cxx_bump(), lib.Bump(); a != 1 || b != 2 {
		fail("the counter of an inline function: %d %d, want 1 2", a, b)
	}
	if r := cxx_vtable(7); r != 7+700 {
		fail("virtual call across packages: %d", r)
	}
	if r := plain_c(5); r != 5*3+1 {
		fail("C calling C++: %d", r)
	}
	fmt.Println("PASS cxx")
}
