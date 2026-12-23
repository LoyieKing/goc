// alias: C symbols with second names, within one object, across the objects of
// a package, and across packages.
package main

import (
	"fmt"
	"os"

	"goc.local/e2e/alias/lib"
)

func main_check() int64

func main() {
	if r := lib.Check(); r != 0 {
		fmt.Println("FAIL alias: lib check", r)
		os.Exit(1)
	}
	if r := main_check(); r != 0 {
		fmt.Println("FAIL alias: main check", r)
		os.Exit(1)
	}
	fmt.Println("PASS alias")
}
