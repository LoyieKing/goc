// Golden: goc go builds the C of every package of the main module the
// program imports, each under its import path; C calls across packages.
package main

import (
	"fmt"
	"os"

	"goc.local/e2e/multipkg/lib"
	"goc.local/e2e/multipkg/lib2"
)

func main() {
	a, b := lib.Add3(20), lib2.Add5(20)
	b2 := lib2.Add5(1)
	c := lib.Count()
	if a != 43 || b != 2045 || b2 != 2007 || c != 1002 {
		fmt.Printf("FAIL multipkg: Add3=%d Add5=%d,%d Count=%d\n", a, b, b2, c)
		os.Exit(1)
	}
	fmt.Println("PASS multipkg")
}
