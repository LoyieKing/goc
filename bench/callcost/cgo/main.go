// The cgo rows of the call-cost cases (go → C, C → go through //export).
package main

/*
#cgo CFLAGS: -O2
#include <stdint.h>
void cc_empty(void);
int64_t cc_int2(int64_t, int64_t);
int64_t cc_int6(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t);
int64_t cc_ptr(int64_t *);
double cc_float3(double, double, double);
int64_t cc_big(int64_t);
int64_t cc_loop_go_int2(int64_t);
int64_t cc_loop_c_int2(int64_t);
*/
import "C"

import "goc.local/callcost/harness"

//export GoCbInt2
func GoCbInt2(a, b C.int64_t) C.int64_t { return a + b }

func main() {
	harness.Main("cgo", []harness.Case{
		{Name: "empty", Run: func(n int) {
			for i := 0; i < n; i++ {
				C.cc_empty()
			}
		}},
		{Name: "int2", Run: func(n int) {
			s := C.int64_t(0)
			for i := 0; i < n; i++ {
				s = C.cc_int2(s, C.int64_t(i))
			}
			harness.Sink = int64(s)
		}},
		{Name: "int6", Run: func(n int) {
			s := C.int64_t(0)
			for i := 0; i < n; i++ {
				s = C.cc_int6(s, 1, 2, 3, 4, C.int64_t(i))
			}
			harness.Sink = int64(s)
		}},
		{Name: "ptr", Run: func(n int) {
			s := int64(0)
			p := (*C.int64_t)(&harness.Cell)
			for i := 0; i < n; i++ {
				s += int64(C.cc_ptr(p))
			}
			harness.Sink = s
		}},
		{Name: "float3", Run: func(n int) {
			s := C.double(0)
			for i := 0; i < n; i++ {
				s = C.cc_float3(s, 0.5, 1)
			}
			harness.SinkF = float64(s)
		}},
		{Name: "cb_int2", Run: func(n int) { harness.Sink = int64(C.cc_loop_go_int2(C.int64_t(n))) }},
		{Name: "cb_floor", Run: func(n int) { harness.Sink = int64(C.cc_loop_c_int2(C.int64_t(n))) }},
		{Name: "spawn", Run: func(n int) { harness.Grow(n, func() { C.cc_empty() }) }},
		// cgo runs C on the system stack: nothing grows; same work as goc's grow.
		{Name: "grow", Run: func(n int) {
			harness.Grow(n, func() { harness.Sink = int64(C.cc_big(C.int64_t(harness.Cell))) })
		}},
	})
}
