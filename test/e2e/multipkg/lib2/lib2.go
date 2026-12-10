// Package lib2's C uses lib's C. Importing lib links it into the program.
package lib2

import _ "goc.local/e2e/multipkg/lib"

func lib2_add5(a int64) int64

// Add5 is 2*a + 5 + 2000 (lib2's helper).
func Add5(a int64) int64 { return lib2_add5(a) }
