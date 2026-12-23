// The Go side of one of Abseil's tests: t_main is its C main.
package main

import (
	"os"

	_ "github.com/LoyieKing/goc/ports/abseil"
	"github.com/LoyieKing/goc/ports/libc"
)

func t_main(argc int32, argv **byte) int32

func main() {
	argv := make([]*byte, len(os.Args)+1)
	for i, a := range os.Args {
		argv[i] = &append([]byte(a), 0)[0]
	}
	libc.Exit(int(t_main(int32(len(os.Args)), &argv[0])))
}
