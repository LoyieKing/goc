// Golden: Go declarations of C functions that goc go accepts although they
// are not spelled like the C ones.
package main

import (
	"fmt"
	"os"
	"time"
	"unsafe"
)

type meters float32

type point struct {
	pos struct{ x meters }
	y   int32
}

type value struct{ word, tag uint64 }

func gd_add(a, b int) int32                                // C reads the low half
func gd_make(point) point                                  // nested, named types
func gd_sum(p point, b struct{ a [5]int64 }) [5]int64      // an array for a struct
func gd_tag(value) value                                   // a union is an integer
func gd_store(p unsafe.Pointer, v uintptr)                 // any pointer
func gd_many(a time.Duration, b int32, c float64, d uint8) // the result is ignored

func main() {
	n := int64(0)
	gd_store(unsafe.Pointer(&n), 7)
	gd_many(time.Second, 1, 2, 3)
	p := gd_make(point{y: 5})
	s := gd_sum(p, struct{ a [5]int64 }{[5]int64{1, 2, 3, 4, 5}})
	v := gd_tag(value{3, 4})
	if n != 7 || gd_add(-3, 1) != -2 || p.pos.x != 1 || p.y != 4 || s != [5]int64{5, 2, 3, 4, 5} || v != (value{3, 5}) {
		fmt.Println("FAIL godecl:", n, p, s, v)
		os.Exit(1)
	}
	fmt.Println("PASS godecl")
}
