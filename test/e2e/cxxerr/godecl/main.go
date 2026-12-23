// goc go must refuse this program: add has C++ linkage, so its symbol is
// _Z3addii and Go cannot name it.
package main

func add(a, b int32) int32
func fine(a int32) int32

func main() { println(add(1, 2), fine(3)) }
