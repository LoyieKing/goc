// The Go side of one test of libc++: t_main is its C main.
package main

import (
	"os"

	"github.com/LoyieKing/goc/ports/libc"
	_ "github.com/LoyieKing/goc/ports/libcxx"
)

func t_main(argc int32, argv **byte) int32

func main() {
	argv := make([]*byte, len(os.Args)+1)
	for i, a := range os.Args {
		argv[i] = &append([]byte(a), 0)[0]
	}
	libc.Exit(int(t_main(int32(len(os.Args)), &argv[0])))
}
