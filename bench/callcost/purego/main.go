// The purego rows of the call-cost cases: clib/callcost.c as a shared
// library (CALLCOST_LIB), loaded without cgo.
package main

import (
	"fmt"
	"os"

	"github.com/ebitengine/purego"
	"goc.local/callcost/harness"
)

func main() {
	lib, err := purego.Dlopen(os.Getenv("CALLCOST_LIB"), purego.RTLD_NOW|purego.RTLD_GLOBAL)
	if err != nil {
		fmt.Fprintln(os.Stderr, "purego:", err)
		os.Exit(1)
	}
	var (
		empty  func()
		int2   func(a, b int64) int64
		int6   func(a, b, c, d, e, f int64) int64
		ptr    func(p *int64) int64
		float3 func(x, y, z float64) float64
		big    func(k int64) int64
		loopFn func(n int64, f uintptr) int64
		loopC  func(n int64) int64
	)
	for name, fp := range map[string]any{
		"cc_empty": &empty, "cc_int2": &int2, "cc_int6": &int6, "cc_ptr": &ptr,
		"cc_float3": &float3, "cc_big": &big, "cc_loop_fn_int2": &loopFn, "cc_loop_c_int2": &loopC,
	} {
		purego.RegisterLibFunc(fp, lib, name)
	}
	cb := purego.NewCallback(func(a, b int64) int64 { return a + b })
	harness.Main("purego", []harness.Case{
		{Name: "empty", Run: func(n int) {
			for i := 0; i < n; i++ {
				empty()
			}
		}},
		{Name: "int2", Run: func(n int) {
			s := int64(0)
			for i := 0; i < n; i++ {
				s = int2(s, int64(i))
			}
			harness.Sink = s
		}},
		{Name: "int6", Run: func(n int) {
			s := int64(0)
			for i := 0; i < n; i++ {
				s = int6(s, 1, 2, 3, 4, int64(i))
			}
			harness.Sink = s
		}},
		{Name: "ptr", Run: func(n int) {
			s := int64(0)
			for i := 0; i < n; i++ {
				s += ptr(&harness.Cell)
			}
			harness.Sink = s
		}},
		{Name: "float3", Run: func(n int) {
			s := 0.0
			for i := 0; i < n; i++ {
				s = float3(s, 0.5, 1)
			}
			harness.SinkF = s
		}},
		{Name: "cb_int2", Run: func(n int) { harness.Sink = loopFn(int64(n), cb) }},
		{Name: "cb_floor", Run: func(n int) { harness.Sink = loopC(int64(n)) }},
		{Name: "spawn", Run: func(n int) { harness.Grow(n, empty) }},
		{Name: "grow", Run: func(n int) { harness.Grow(n, func() { harness.Sink = big(harness.Cell) }) }},
	})
}
