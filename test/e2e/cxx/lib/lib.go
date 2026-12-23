// Package lib is the second package with the shared header.
package lib

import "unsafe"

func lib_shared() uintptr
func lib_bump() int64

func Shared() uintptr { return lib_shared() }
func Bump() int64     { return lib_bump() }

func GoString(p *byte) string {
	n := 0
	for *(*byte)(unsafe.Add(unsafe.Pointer(p), n)) != 0 {
		n++
	}
	return string(unsafe.Slice(p, n))
}
