// A CPU profile of C code: every sample's stack must lead from the C function
// to main.main. Go unwinds by the SP table alone, so a table that is wrong
// between two pushes or pops loses the callers there, or worse. The runtime
// takes the samples; run.sh reads them with go tool pprof.
package main

import (
	"fmt"
	"os"
	"runtime/pprof"
	"time"
)

//go:noescape
func prof_run(n int64) int64

func main() {
	f, err := os.Create(os.Args[1])
	if err == nil {
		err = pprof.StartCPUProfile(f)
	}
	if err != nil {
		fmt.Println("FAIL cpuprof:", err)
		os.Exit(1)
	}
	var s int64
	for t := time.Now(); time.Since(t) < 4*time.Second; {
		s += prof_run(100000)
	}
	pprof.StopCPUProfile()
	if err := f.Close(); err != nil {
		fmt.Println("FAIL cpuprof:", err)
		os.Exit(1)
	}
	fmt.Println("ran", s != 0)
}
