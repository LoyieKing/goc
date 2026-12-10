// Package harness times one call per op for every implementation of the
// call-cost cases (docs/benchmark/README.md, "Go 与 goc 互相调用的开销") and
// prints one CALLCOST line per case: {"impl", "case", "ns", "n"}, ns per call.
package harness

import (
	"encoding/json"
	"fmt"
	"os"
	"runtime"
	"testing"
)

// Case is one measured call shape. Run(n) makes n calls (n ops for the
// goroutine cases).
type Case struct {
	Name string
	Run  func(n int)
}

// Cell is a non-moving int64 (package data) for the pointer cases.
var Cell int64 = 41

// Sink keeps results alive.
var Sink int64
var SinkF float64

// Main times each case once and prints its line. The order is fixed so
// rounds of different implementations interleave the same way.
func Main(impl string, cases []Case) {
	runtime.GOMAXPROCS(1)
	for _, c := range cases {
		r := testing.Benchmark(func(b *testing.B) { c.Run(b.N) })
		ns := float64(r.T.Nanoseconds()) / float64(r.N)
		line, _ := json.Marshal(map[string]any{"impl": impl, "case": c.Name, "ns": ns, "n": r.N})
		fmt.Printf("CALLCOST %s\n", line)
	}
	os.Stdout.Sync()
}

// Grow is the stack-growth case: each op starts a goroutine (fresh stack)
// and makes one call whose frame does not fit it, so the call's prologue
// runs morestack and copies the stack. Spawn is the same without the big
// frame: its time is the floor to subtract.
func Grow(n int, call func()) {
	done := make(chan struct{})
	for i := 0; i < n; i++ {
		go func() { call(); done <- struct{}{} }()
		<-done
	}
}
