package main

import (
	"fmt"
	"os"

	"github.com/LoyieKing/goc/ports/libc"
)

func smoke() int32

func main() {
	r := smoke()
	libc.Flush()
	if r != 0 {
		fmt.Println("FAIL smoke", r)
		os.Exit(1)
	}
	fmt.Println("PASS smoke")
}
