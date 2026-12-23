// Templates: a dependent type has no size or layout, so nothing in a template
// is described (clang recursed for ever on the first <vector>); its
// instantiations are, each with its own types.
#include "goc.h"

template <class T> struct Pair { T a, b; };
template <class T, int N> struct Vec {
  T *data;
  Pair<T> items[N];
  typedef Pair<T> value;
  Vec(const Vec &, value);
  template <class U> value at(Pair<U> i, T t, _BitInt(N) bits);
  friend Pair<T> merge(Vec a, Pair<T> b) { return b; }
  struct Inner { T t; int bits : N; };
  Inner inner(Inner i, void (*f)(Inner));
};
template <class T, int N> template <class U>
Pair<T> Vec<T, N>::at(Pair<U> i, T t, _BitInt(N) bits) { return {t, t}; }
template <class T> auto deduced(Pair<T> p) { return p; }
template <class... A> long all(Pair<A>... a) { return sizeof...(a); }
enum class E : int;
template <class T> struct Holder { enum F : T; Pair<F> f(Pair<F>); };

template <class T> long half(Pair<T> p) { return p.a; }
long uses(Pair<int> p, Pair<double> q) { return half(p) + half(q); }

// The signature of a Go func value may depend on the parameter as well.
template <class T> using fn = long(Pair<T>, long);
template <class T> long callGo(gofunc(fn<T>) f, Pair<T> p) { return f(p, 1); }
long usesGo(gofunc(fn<float>) f, Pair<float> p) { return callGo(f, p); }

#ifdef BAD
union U { long l; double d; };
template <class T> using one = long(T);
template <class T> long bad(gofunc(one<T>) f, T t) { return f(t); }
long usesBad(U u) { return bad<U>(nullptr, u); }
long fine(gofunc(one<long>) f) { return bad<long>(f, 1); }
template <class T> sptr(T) twice(sptr(T) p) { return p; }
long *a(long *p) { return twice<long>(p); }
char *b(char *p) { return twice<char>(p); }
#endif

// RUN: %goc-clang -std=c++20 -fno-exceptions -fno-rtti -S -emit-llvm -O0 -o %t.ll %s
// RUN: FileCheck %s < %t.ll
// CHECK-DAG: c"goc.abi|i64|{8,4:i32@0,i32@4}\00"
// CHECK-DAG: c"goc.abi|i64|{16,8:f64@0,f64@8}\00"
// CHECK-DAG: c"goc.color.gptr|i64|{8,4:f32@0,f32@4}|i64\00"
// CHECK-NOT: c"goc.color.gptr|i64|?
// CHECK: @llvm.global.annotations = {{.*}}@_Z4halfIiEl4Pair
// RUN: not %goc-clang -std=c++20 -fno-exceptions -fno-rtti -fsyntax-only -DBAD %s 2>&1 | FileCheck --check-prefix=BAD %s
// BAD: :[[#@LINE-16]]:{{.*}} error: goc: a Go func value (gptr function pointer) takes union U as parameter 1
// BAD: error: goc: sptr escape
// BAD-NOT: error: goc
// BAD: 2 errors generated.
