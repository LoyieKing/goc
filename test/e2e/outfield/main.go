// A callee writes a stack pointer into a field of the caller's stack
// struct; the stack moves; the caller uses the field (docs/language.md
// §8.4). Every case runs on a fresh goroutine at several depths, so the
// copy happens while the field holds the pointer.
package main

import (
	"fmt"
	"os"
	"unsafe"
)

func of_out_param(depth int64) int64
func of_sret(depth int64) int64
func of_array(depth int64) int64
func of_nested(depth int64) int64
func of_ctx(depth int64) int64
func of_go(depth int64) int64
func of_loop(depth int64) int64
func of_small_ret(depth int64) int64
func of_small_byval(depth int64) int64
func of_small_copy_out(depth int64) int64
func of_ptr_out(depth int64) int64
func of_deep(depth int64) int64
func of_deep_pass(depth int64) int64
func of_deep_by_value(depth int64) int64

type ref struct {
	tag int64
	p   *int64
	pad int64
	q   *int64
}

func grow(n int64) int64 {
	var buf [256]byte
	buf[n&255] = byte(n)
	if n == 0 {
		return 1
	}
	return grow(n-1) + 1 + int64(buf[n&255]&0)
}

// goFill gets pointers into the C caller's frame (they are on this
// goroutine's stack). It stores one into the C struct, as a C callee would.
func goFill(t unsafe.Pointer, x unsafe.Pointer) {
	r := (*ref)(t)
	r.tag = 9
	*(*uintptr)(unsafe.Pointer(&r.p)) = uintptr(x)
}

func main() {
	cases := []struct {
		name string
		f    func(int64) int64
	}{
		{"out_param", of_out_param},
		{"sret", of_sret},
		{"array", of_array},
		{"nested", of_nested},
		{"ctx", of_ctx},
		{"go", of_go},
		{"loop", of_loop},
		{"small_ret", of_small_ret},
		{"small_byval", of_small_byval},
		{"small_copy", of_small_copy_out},
		{"ptr_out", of_ptr_out},
		{"deep", of_deep},
		{"deep_pass", of_deep_pass},
		{"deep_by_value", of_deep_by_value},
	}
	bad := 0
	for _, c := range cases {
		failed := 0
		for d := int64(1); d <= 64; d += 7 {
			done := make(chan int64)
			go func() { done <- c.f(d) }()
			if got := <-done; got != 0 {
				if failed == 0 {
					fmt.Printf("FAIL outfield %s depth=%d: check %d\n", c.name, d, got)
				}
				failed++
			}
		}
		bad += failed
	}
	if bad != 0 {
		os.Exit(1)
	}
	fmt.Println("PASS outfield")
}
