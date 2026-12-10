// The goc implementation of the call-cost cases (go → goc, goc → go).
package main

import "goc.local/callcost/harness"

func cc_empty()
func cc_int2(a, b int64) int64
func cc_int6(a, b, c, d, e, f int64) int64
func cc_ptr(p *int64) int64
func cc_float3(x, y, z float64) float64
func cc_big(k int64) int64
func cc_loop_go_int2(n int64) int64
func cc_loop_c_int2(n int64) int64

func main() {
	harness.Main("goc", []harness.Case{
		{Name: "empty", Run: func(n int) {
			for i := 0; i < n; i++ {
				cc_empty()
			}
		}},
		{Name: "int2", Run: func(n int) {
			s := int64(0)
			for i := 0; i < n; i++ {
				s = cc_int2(s, int64(i))
			}
			harness.Sink = s
		}},
		{Name: "int6", Run: func(n int) {
			s := int64(0)
			for i := 0; i < n; i++ {
				s = cc_int6(s, 1, 2, 3, 4, int64(i))
			}
			harness.Sink = s
		}},
		{Name: "ptr", Run: func(n int) {
			s := int64(0)
			for i := 0; i < n; i++ {
				s += cc_ptr(&harness.Cell)
			}
			harness.Sink = s
		}},
		{Name: "float3", Run: func(n int) {
			s := 0.0
			for i := 0; i < n; i++ {
				s = cc_float3(s, 0.5, 1)
			}
			harness.SinkF = s
		}},
		{Name: "cb_int2", Run: func(n int) { harness.Sink = cc_loop_go_int2(int64(n)) }},
		{Name: "cb_floor", Run: func(n int) { harness.Sink = cc_loop_c_int2(int64(n)) }},
		{Name: "spawn", Run: func(n int) { harness.Grow(n, cc_empty) }},
		{Name: "grow", Run: func(n int) { harness.Grow(n, func() { harness.Sink = cc_big(harness.Cell) }) }},
	})
}
