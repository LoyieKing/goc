// A program that defines operator new, operator delete and
// __cxa_pure_virtual itself.
package main

import (
	"fmt"
	"os"

	"goc.local/e2e/cxxnew/lib"
)

func user_forms() int64
func user_owns(p *int64) bool
func user_deletes() int64

func main() {
	fail := func(format string, args ...any) {
		fmt.Printf("FAIL cxxnew override: "+format+"\n", args...)
		os.Exit(1)
	}
	if line := user_forms(); line != 0 {
		fail("user.cpp:%d", line)
	}
	p, q := lib.New(), lib.NewNothrow()
	if !user_owns(p) || !user_owns(q) || *p != 5 || *q != 6 {
		fail("package lib does not use the program's operator new")
	}
	n := user_deletes()
	lib.Delete(p)
	if user_deletes() != n+1 {
		fail("package lib does not use the program's operator delete")
	}
	if r := pureCalls(); r != "pure" {
		fail("the program's __cxa_pure_virtual was not called: %v", r)
	}
	fmt.Println("PASS cxxnew override")
}
