// Tainted frame addresses across calls that move the stack (taint.c).
package main

import (
	"fmt"
	"os"
	"strconv"
)

func t_sub(x, d int64) int64
func t_neg(x, d int64) int64
func t_xor(x int64, key uint64, d int64) int64
func t_mask(x, d int64) int64
func t_many(x int64, key uint64, d int64) int64
func t_diff(x, d int64) int64
func t_fields(first, d int64) int64
func t_raw(x, y, d int64) int64
func t_uarr(x, d int64) int64
func t_wide64(x, d int64) int64
func t_wide80(x, d int64) int64
func t_wide128(x, d int64) int64

func grow(n int64) int64 {
	var b [256]byte
	b[n&255] = byte(n)
	if n == 0 {
		return 1
	}
	return grow(n-1) + int64(b[n&255]&0)
}

func main() {
	// GOC_TAINT_OPT is the -O level the C was built at. Values the backend
	// keeps in registers are repaired at the machine level; at lower levels
	// the same values live in memory as integers of unknown provenance, which
	// nothing repairs (docs/language.md §8.5). Unset: run every case.
	opt := 3
	if v := os.Getenv("GOC_TAINT_OPT"); v != "" {
		opt, _ = strconv.Atoi(v)
	}
	cases := []struct {
		name string
		f    func(x, d int64) int64
		min  int // lowest -O level the case holds at
	}{
		{"sub", t_sub, 0},
		{"neg", t_neg, 1},
		{"xor", func(x, d int64) int64 { return t_xor(x, 0x5a5a5a5a5a5a5a5a, d) }, 1},
		{"mask", t_mask, 0},
		{"many", func(x, d int64) int64 { return t_many(x, 0x1234567, d) }, 1},
		{"diff", t_diff, 0},
		{"fields", func(x, d int64) int64 { return t_fields(x%9, d) }, 0},
		{"raw", func(x, d int64) int64 { return t_raw(x*8, (x%5)*8, d) }, 1},
		{"uarr", t_uarr, 0},
		{"wide64", t_wide64, 2},
		{"wide80", t_wide80, 2},
		{"wide128", t_wide128, 2},
	}
	bad := 0
	for _, c := range cases {
		if opt < c.min {
			continue
		}
		failed := 0
		for d := int64(1); d < 80; d += 6 {
			for _, x := range []int64{3, 17, 40} {
				done := make(chan int64)
				go func() { done <- c.f(x, d) }()
				if got := <-done; got != 0 {
					if failed == 0 {
						fmt.Printf("FAIL taint %s x=%d depth=%d: check %d\n", c.name, x, d, got)
					}
					failed++
				}
			}
		}
		bad += failed
	}
	if bad != 0 {
		os.Exit(1)
	}
	fmt.Println("PASS taint")
}
