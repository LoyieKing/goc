#include "goc.h"
extern "C" {
__go_extern("main.pause") void go_pause(long ms);
}
static long made;

struct Slow {
  long a, b;
  Slow *self;
  explicit Slow(long id) : a(id), self(this) {
    go_pause(20); // the goroutine sleeps; others run and arrive here
    b = ~id;
    __atomic_fetch_add(&made, 1, __ATOMIC_RELAXED);
  }
  long check(long id) const { return a == id && b == ~id && self == this; }
};

template <int N> Slow &instance() {
  static Slow s(N);
  return s;
}
// A static whose initialiser needs another one.
static Slow &outer() {
  static Slow s(instance<100>().a + 1);
  return s;
}
extern "C" long guard_get(long which) {
  switch (which) {
  case 0: return instance<0>().check(0);
  case 1: return instance<1>().check(1);
  case 2: return instance<2>().check(2);
  default: return outer().check(101);
  }
}
extern "C" long guard_made() { return __atomic_load_n(&made, __ATOMIC_RELAXED); }

// An initialiser that needs the static it initialises.
static long loop(long n);
static long self(long n) {
  static long v = loop(n);
  return v;
}
static long loop(long n) { return self(n) + 1; }
extern "C" long guard_recurse(long n) { return self(n); }
