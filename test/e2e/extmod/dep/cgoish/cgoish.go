//go:build cgo

// Package cgoish has C for cgo: goc go must leave its .c alone. Without
// cgo (goc go builds with CGO_ENABLED=0) nocgo.go is used instead.
package cgoish

// int cgoish_value(void);
import "C"

// Value is 7 with cgo.
func Value() int { return int(C.cgoish_value()) }
