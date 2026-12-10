// Golden: goc go builds the C of a goc package in another module
// (extmod/dep, a replace target, made read-only by run.sh like the module
// cache) and leaves the C of a cgo package there alone.
package main

import (
	"fmt"
	"os"

	"goc.local/extdep/calc"
	"goc.local/extdep/cgoish"
)

func extmod_twice_mul3(a int64) int64

func main() {
	a, b, c := calc.Mul3(5), extmod_twice_mul3(4), cgoish.Value()
	if a != 40 || b != 56 || c != 7 {
		fmt.Printf("FAIL extmod: Mul3=%d twice=%d cgoish=%d\n", a, b, c)
		os.Exit(1)
	}
	fmt.Println("PASS extmod")
}
