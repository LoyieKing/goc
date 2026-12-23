// d8, V8's shell, as a Go program built with CGO_ENABLED=0. V8's own tests run
// with it (../test.sh goc).
//
// D8_CPUPROFILE=FILE writes a CPU profile of the run (go tool pprof). The time
// in generated code is at runningJavaScript, under the C++ that called it.
package main

import (
	"fmt"
	"os"
	"runtime/pprof"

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
	if name := os.Getenv("D8_CPUPROFILE"); name != "" {
		f, err := os.Create(name)
		if err == nil {
			err = pprof.StartCPUProfile(f)
		}
		if err != nil {
			fmt.Fprintln(os.Stderr, "d8:", err)
			os.Exit(2)
		}
	}
	status := d8_main(int32(len(os.Args)), &argv[0])
	pprof.StopCPUProfile()
	libc.Exit(int(status))
}
