// Package lib defines C symbols with second names.
package lib

func lib_check() int64

// Check uses them from another file of the package.
func Check() int64 { return lib_check() }
