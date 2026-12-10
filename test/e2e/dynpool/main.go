// The --fast-stack-alloca pool is one per goroutine, not one per object:
// a.c and b.c bump the same pool (see a.c).
package main

import (
	"fmt"
	"os"
)

func dynpool_gap(n, m int32) int64
func dynpool_rewinds(n int32) int64

func main() {
	bad := false
	for _, c := range []struct{ n, m int32 }{{1, 1}, {16, 8}, {100, 40}, {4096, 1}} {
		want := int64(c.n+15)&^15 + 32 // inner's frame header
		if got := dynpool_gap(c.n, c.m); got != want {
			fmt.Printf("FAIL dynpool: n=%d: inner block at outer%+d, want %+d\n", c.n, got, want)
			bad = true
		}
	}
	if got := dynpool_rewinds(64); got != 0 {
		fmt.Printf("FAIL dynpool: the pool did not rewind on return (%+d)\n", got)
		bad = true
	}
	if bad {
		os.Exit(1)
	}
	fmt.Println("PASS dynpool")
}
