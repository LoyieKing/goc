//go:build !cgo

package cgoish

// Value is 7 without cgo too.
func Value() int { return 7 }
