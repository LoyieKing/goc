// goc go must refuse this program: two packages have a strong definition of
// what package main defines weakly.
package main

import (
	"goc.local/e2e/cxxerr/dup/a"
	"goc.local/e2e/cxxerr/dup/b"
)

func run() int32

func main() { println(run(), a.Run(), b.Run()) }
