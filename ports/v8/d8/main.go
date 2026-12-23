// d8, V8's shell, as a Go program built with CGO_ENABLED=0. V8's own tests run
// with it (../test.sh goc).
package main

import (
	"os"

	"github.com/LoyieKing/goc/ports/libc"
	_ "github.com/LoyieKing/goc/ports/v8"
)

func d8_main(argc int32, argv **byte) int32

// V8 keeps pointers to its arguments.
var argv []*byte

func main() {
	for _, a := range os.Args {
		argv = append(argv, &append([]byte(a), 0)[0])
	}
	argv = append(argv, nil)
	libc.Exit(int(d8_main(int32(len(os.Args)), &argv[0])))
}
