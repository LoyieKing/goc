// Package b defines the C function dup_val, as does its sibling.
package b

func dup_val() int64

// Val calls dup_val.
func Val() int64 { return dup_val() }
