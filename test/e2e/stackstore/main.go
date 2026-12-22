// Golden for --check-stack-stores (stackstore.c): stackstore NAME.
package main

import (
	"fmt"
	"os"
	"unsafe"
)

type item struct {
	N int64
	P *int64
	U *int64
}

//go:noescape
func ss_global(p *int64)

//go:noescape
func ss_copy(p *int64)

//go:noescape
func ss_callee(p *int64)

//go:noescape
func ss_shadow(p *int64)

//go:noescape
func ss_xchg(p *int64)

//go:noescape
func ss_fine(p *int64, out *item)

func main() {
	a := [2]int64{7, 8}
	switch os.Args[1] {
	case "global":
		ss_global(&a[0])
	case "copy":
		ss_copy(&a[0])
	case "callee":
		ss_callee(&a[0])
	case "shadow":
		ss_shadow(&a[0])
	case "xchg":
		ss_xchg(&a[0])
	case "fine":
		var it item
		ss_fine(&a[0], &it)
		if it.N != 2 || it.P != &a[1] || *it.P != 8 {
			fmt.Println("FAIL", it.N, unsafe.Pointer(it.P))
			os.Exit(1)
		}
	}
	fmt.Println("PASS stackstore", os.Args[1])
}
