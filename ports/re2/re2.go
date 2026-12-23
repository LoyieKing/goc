// Package re2 is RE2 (C++) for code compiled by goc: a program that links the
// objects of ports/re2 imports it, so that its global constructors run first.
// It is here to test goc's C++ library from end to end; Go's own regexp
// package does the same job.
package re2

import _ "github.com/LoyieKing/goc/ports/abseil"
