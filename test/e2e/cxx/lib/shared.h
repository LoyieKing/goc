// Included by both packages.
#pragma once

inline int sharedVar = 42;

template <class T> struct Counter {
  static long total;
  static long next() { return ++total; }
};
template <class T> long Counter<T>::total = 0;

inline long bumpShared() {
  static Counter<int> *c = new Counter<int>;
  return c->next();
}

struct Shape {
  virtual ~Shape() {}
  virtual long area() const { return 0; }
  long twice() const { return 2 * area(); }
};
template <int N> struct Scaled : Shape {
  long v;
  explicit Scaled(long v) : v(v) {}
  long area() const override { return v * N; }
};
Shape *makeScaled(long v); // in lib
