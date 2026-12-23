// varargs: C's variadic functions with long double arguments, called at both
// alignments of the stack pointer.
package main

import (
	"fmt"
	"os"
	"runtime"
)

func check() int64
func misaligned() int64

//go:noinline
func use(p *uintptr) {}

//go:noinline
func frame4() (int64, int64) {
	var a [4]uintptr
	use(&a[0])
	return check(), misaligned() + int64(a[0])
}

//go:noinline
func frame5() (int64, int64) {
	var a [5]uintptr
	use(&a[0])
	return check(), misaligned() + int64(a[0])
}

func main() {
	r4, m4 := frame4()
	r5, m5 := frame5()
	if r4 != 0 || r5 != 0 {
		fmt.Println("FAIL varargs: check", r4, "misaligned", m4, "and", r5, "misaligned", m5)
		os.Exit(1)
	}
	if m4 == m5 && runtime.GOARCH == "amd64" {
		fmt.Println("FAIL varargs: both calls had the same alignment", m4)
		os.Exit(1)
	}
	fmt.Println("PASS varargs")
}
