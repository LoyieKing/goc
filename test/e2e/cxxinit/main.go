// C++ global constructors: when they run, in which order, and that global
// destructors never do.
package main

import (
	"fmt"
	"os"
	"reflect"
	"sort"

	"goc.local/e2e/cxxinit/dep"
)

func init_deep() int64
func init_sum() int64
func init_once() int64

// Declared before anything else, and in a file whose name sorts late.
var (
	deep = init_deep()
	sum  = init_sum()
)

var fromCtor int64

func initGo(v int64) { fromCtor += v }

func init() { dep.Note(40) }

func main() {
	fail := func(format string, args ...any) {
		fmt.Printf("FAIL cxxinit: "+format+"\n", args...)
		os.Exit(1)
	}
	if dep.Answer != 42 {
		fail("package dep: %d", dep.Answer)
	}
	if deep != 4000*4001/2 || sum != 60 {
		fail("a Go variable's initialiser ran before the constructors: %d %d", deep, sum)
	}
	if init_once() != 23+24 {
		fail("inline and template variables: %d", init_once())
	}
	got := dep.Log()
	// 23 and 24 (inline variables, template members) are unordered.
	var ordered, once []int64
	for _, id := range got {
		if id == 23 || id == 24 {
			once = append(once, id)
		} else {
			ordered = append(ordered, id)
		}
	}
	sort.Slice(once, func(i, j int) bool { return once[i] < once[j] })
	if want := []int64{1, 2, 10, 11, 13, 12, 20, 21, 22, 25, 30, 40}; !reflect.DeepEqual(ordered, want) {
		fail("order %v, want %v", ordered, want)
	}
	if want := []int64{23, 24}; !reflect.DeepEqual(once, want) {
		fail("inline and template variables constructed: %v, want %v", once, want)
	}
	if fromCtor != deep {
		fail("Go called from a constructor: %d", fromCtor)
	}
	fmt.Println("PASS cxxinit")
}
