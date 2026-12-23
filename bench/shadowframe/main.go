// The cost of one shadow frame (frame.c). Usage: shadowframe CASE N; prints
// ns per call. run.sh runs it.
package main

import (
	"fmt"
	"os"
	"strconv"
	"time"
)

func sf_plain(n int64) int64
func sf_outermost(n int64) int64
func sf_nested(n int64) int64

func main() {
	f := map[string]func(int64) int64{
		"plain": sf_plain, "outermost": sf_outermost, "nested": sf_nested,
	}[os.Args[1]]
	n, err := strconv.ParseInt(os.Args[2], 10, 64)
	if f == nil || err != nil {
		panic("usage: shadowframe plain|outermost|nested N")
	}
	t0 := time.Now()
	if f(n) != n*(n-1)/2*3+n {
		panic("wrong sum")
	}
	fmt.Printf("%.3f\n", float64(time.Since(t0).Nanoseconds())/float64(n))
}
