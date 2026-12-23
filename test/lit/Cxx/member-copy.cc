// A class with a pointer passed by value and copied into a member of *this:
// the pointer may be a stack address or a C one, so the copy, whose target
// goc-stackmap cannot follow, is no error (amd64 passes H as a ptr).
// RUN: %goc-clang --target=x86_64-unknown-linux-gnu -std=c++20 -emit-llvm -S -O0 -Xclang -disable-O0-optnone %s -o %t.ll
// RUN: %opt-goc -passes=goc-stackmap -goc-arg-slots -S %t.ll -o - | FileCheck %s
struct H { void *p; };
H next(H);
struct G {
  H h, i;
  long k;
  G(H h) : h(h), i(next(h)) {}
};
// CHECK-LABEL: define linkonce_odr{{.*}} @_ZN1GC2E1H
// CHECK: call void @llvm.memcpy
void make(G *g, H h) { *g = G(h); }
