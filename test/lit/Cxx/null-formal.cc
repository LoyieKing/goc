// A file-local member function whose pointer parameter is null at every call
// (unique_ptr::reset() called by the destructor only): the parameter is not a
// stack address, so storing it through `this` is no escape. With one caller
// that passes a local, the local goes to the shadow stack.
// RUN: %goc-clang -std=c++20 -fno-exceptions -fno-rtti -emit-llvm -S -O0 -Xclang -disable-O0-optnone %s -o %t.ll
// RUN: %opt-goc -passes=goc-cxx,goc-color-escape -default-ptr-color=cptr -S %t.ll -o - 2>&1 | FileCheck %s
// RUN: %goc-clang -DLOCAL -std=c++20 -fno-exceptions -fno-rtti -emit-llvm -S -O0 -Xclang -disable-O0-optnone %s -o %t.l.ll
// RUN: %opt-goc -passes=goc-cxx,goc-color-escape -default-ptr-color=cptr -S %t.l.ll -o - 2>&1 | FileCheck --check-prefix=LOCAL %s

namespace {
struct Owner {
  long *p;
  void reset(long *q = nullptr) { set(q); }
  void set(long *q) {
    long *old = p;
    p = q;
    if (old)
      *old = 0;
  }
  ~Owner() { reset(); }
};
} // namespace

long f(long *q) {
  Owner o{q};
#ifdef LOCAL
  long x = 1;
  o.reset(&x);
#endif
  return *q;
}
// CHECK: summary: 0 error(s)
// CHECK-NOT: @goc_shadowalloc(
// LOCAL: summary: 0 error(s)
