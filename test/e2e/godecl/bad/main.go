// Every declaration is wrong; goc go reports each at its line, with the text
// after BAD (BAD-amd64: for that target only).
package main

type point struct {
	x float32
	y int32
}

func gd_add(a, b int32) int                             // BAD Go reads the result (int) as a 64-bit integer, C returns a 32-bit integer
func gd_make(p uint64) uint64                           // BAD does not match
func gd_sum(p point, b [5]int64) [4]int64               // BAD C returns more than the result
func gd_tag(v [2]uint64) (a, b uint64)                  // BAD does not match
func gd_store(p *int64, v int64) bool                   // BAD C returns nothing
func gd_many(a int64, b int8, c float64, d uint8) int64 // BAD Go passes parameter 2 (b int8)
func gd_first(h [600]byte) int64                        // BAD-amd64 pass a pointer instead
func gd_var(n int32) int32                              // BAD variadic functions are unsupported

func main() {}
