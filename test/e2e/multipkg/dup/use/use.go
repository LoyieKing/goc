// Package use calls dup_val from C, which two packages define.
package use

import (
	_ "goc.local/e2e/multipkg/dup/a"
	_ "goc.local/e2e/multipkg/dup/b"
)

func use_dup() int64

// Use calls use_dup.
func Use() int64 { return use_dup() }
