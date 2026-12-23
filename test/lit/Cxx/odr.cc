// The linker keeps one file's copy of an inline function. What this file
// knows about a strong function it calls from one (here: keep's body), the
// other files may not, and the other way round; what an inline function
// does with its parameters is only known if its whole call tree is inline.
// RUN: %goc-clang --target=x86_64-unknown-linux-gnu -std=c++20 -fno-exceptions -fno-rtti -emit-llvm -S -O0 -Xclang -disable-O0-optnone %s -o %t.ll
// RUN: %goc-color-escape %t.ll -o - | FileCheck %s

long *kept;
void keep(long *p) { kept = p; }   // strong: any file may call it
long look(long *p) { return *p; }  // strong too, and harmless

inline long lookInline(long *p) { return *p; }

// A local of an inline function whose address goes to a strong function of
// this file is on the shadow stack if that function keeps it.
// CHECK-LABEL: define linkonce_odr{{.*}} @_Z6inKeptv
// CHECK: goc_shadowalloc
inline long inKept() { long x = 1; keep(&x); return x; }
// CHECK-LABEL: define linkonce_odr{{.*}} @_Z6inPurev
// CHECK-NOT: goc_shadowalloc
// CHECK: ret i64
inline long inPure() { long x = 1; return lookInline(&x); }

long use() { return inKept() + inPure() + look(kept); }
