// Package lib has C in a package other than main.
package lib

func lib_add3(a int64) int64
func lib_count() int64

func goTwice(x int64) int64 { return 2 * x }

// Add3 is 2*a + 3, computed in C (which calls goTwice).
func Add3(a int64) int64 { return lib_add3(a) }

// Count is 1000 plus how many times lib2's C bumped lib_counter.
func Count() int64 { return lib_count() }
