/* PASS: gptr stored into a gptr field of C memory (which Go does not scan:
 * the program keeps the object reachable from Go, docs/language.md §8.5). */
#include "goc.h"

struct GoBox {
  gptr(int) p;
};

struct GoBox g_go;

void ok_gptr(gptr(int) g) {
  g_go.p = g;
  g_go.p = 0;
}

// RUN: %goc-clang-ll -o %t.ll %s
// RUN: %goc-color-escape %t.ll -o %t.color.ll 2>&1 | FileCheck %s
// RUN: %goc-color-escape -default-ptr-color=cptr %t.ll -o %t.color.ll 2>&1 | FileCheck %s
// CHECK: summary: 0 error(s)
// CHECK-SAME: go-memory writes=0
