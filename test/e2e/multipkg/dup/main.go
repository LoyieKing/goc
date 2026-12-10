// goc go must refuse this program: package use's C calls dup_val, which
// packages a and b both define.
package main

import "goc.local/e2e/multipkg/dup/use"

func main() { println(use.Use()) }
