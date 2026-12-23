// Package libcxx is LLVM's libc++ for C++ code compiled by goc: a program that
// links the objects of ports/libcxx imports it, so that the library's global
// constructors (std::cout and the like) run before the program's. See
// README.md.
package libcxx

import _ "github.com/LoyieKing/goc/ports/libc"
