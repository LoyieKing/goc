// One copy per program of what C++ defines in every file that needs it, and
// strong definitions before weak ones, in one package and across packages.
package main

import (
	"fmt"
	"os"
	"sync"

	"goc.local/e2e/cxxodr/lib"
)

func odr_run(v int64) int64
func odr_address() uintptr
func odr_vtable() uintptr
func odr_add() int64
func odr_head() uintptr
func odr_count() int64
func odr_triple(v int64) int64
func odr_data() int64
func main_hook() int64
func main_both() uintptr

func fail(format string, args ...any) {
	fmt.Printf("FAIL cxxodr: "+format+"\n", args...)
	os.Exit(1)
}

func main() {
	var wg sync.WaitGroup
	for g := int64(0); g < 16; g++ {
		g := g
		wg.Add(1)
		go func() {
			defer wg.Done()
			for i := int64(0); i < 100; i++ {
				v := g*100 + i
				// (v+1)+(v+1), v+1, 0+5
				want := 3*v + 3 + 5
				if a, b := odr_run(v), lib.Odr(v); a != want || b != want {
					fail("inline functions on a moving stack: %d %d, want %d", a, b, want)
				}
			}
		}()
	}
	wg.Wait()

	same := func(what string, a, b uintptr) {
		if a != b || a == 0 {
			fail("%s: %#x here, %#x in lib", what, a, b)
		}
	}
	same("inline function", odr_address(), lib.Address())
	same("vtable", odr_vtable(), lib.Vtable())
	same("static member", odr_head(), lib.Head())
	same("weak in both", main_both(), lib.Both())
	if a, b, c := odr_add(), lib.Add(), odr_add(); a != 101 || b != 102 || c != 103 {
		fail("the static of an inline member: %d %d %d", a, b, c)
	}
	if n := odr_count(); n != 303 {
		fail("template statics: %d", n)
	}
	eq := func(what string, got, want int64) {
		if got != want {
			fail("%s: %d, want %d", what, got, want)
		}
	}
	eq("extern template", odr_triple(5), 15)
	eq("specialisation in another package", lib.Name(), 32)
	eq("data-only file", odr_data(), 43+4)
	eq("strong function here", main_hook(), 2)
	eq("strong function in lib", lib.Hook(), 2)
	eq("strong variable in lib", lib.Tunable(), 20)
	eq("weak only", lib.Here(), 8)
	eq("undefined weak", lib.Absent(), 0)
	eq("weak reference to a definition", lib.Present(), 16)
	eq("table: strong", lib.FromTable(0), 2)
	eq("table: undefined", lib.FromTable(1), -1)
	eq("table: weak", lib.FromTable(2), 7)
	fmt.Println("PASS cxxodr")
}
