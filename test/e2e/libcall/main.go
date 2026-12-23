// Calls the backend makes for an operation (an __int128 division, fmod...)
// in which the stack moves: see libcall.c. Every case runs on a fresh
// goroutine at several depths.
package main

import (
	"fmt"
	"os"
)

func lc_div(depth int64) int64
func lc_conv(depth int64) int64
func lc_fmod(depth int64) int64
func lc_floor(depth int64) int64
func lc_field(depth int64) int64

func grow(n int64) int64 {
	var buf [256]byte
	buf[n&255] = byte(n)
	if n == 0 {
		return 1
	}
	return grow(n-1) + 1 + int64(buf[n&255]&0)
}

func main() {
	cases := []struct {
		name string
		f    func(int64) int64
	}{
		{"div", lc_div},
		{"conv", lc_conv},
		{"fmod", lc_fmod},
		{"floor", lc_floor},
		{"field", lc_field},
	}
	bad := 0
	for _, c := range cases {
		failed := 0
		for d := int64(1); d <= 64; d += 7 {
			done := make(chan int64)
			go func() { done <- c.f(d) }()
			if got := <-done; got != 0 {
				if failed == 0 {
					fmt.Printf("FAIL libcall %s depth=%d: check %d\n", c.name, d, got)
				}
				failed++
			}
		}
		bad += failed
	}
	if bad != 0 {
		os.Exit(1)
	}
	fmt.Println("PASS libcall")
}
