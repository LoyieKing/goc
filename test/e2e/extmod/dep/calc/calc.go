// Package calc is a goc package in a module other than the main one: C
// with no cgo. goc go compiles its calc.c (test/e2e/extmod).
package calc

func calc_mul3(a int64) int64

func goSquare(x int64) int64 { return x * x }

// Mul3 is 3*a + a*a, computed in C (which calls goSquare).
func Mul3(a int64) int64 { return calc_mul3(a) }
