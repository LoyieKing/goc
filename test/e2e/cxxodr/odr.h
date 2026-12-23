// Included by files of both packages: everything here is defined in each.
#pragma once

long helper(long *p, int n);  // package lib
void keep(long **slot, long *p); // package main

__attribute__((noinline)) inline long deepen(long n) {
  volatile long pad[24];
  pad[n % 24] = n;
  return n ? deepen(n - 1) + pad[n % 24] - n : 0;
}
// The linker keeps one file's copy. A file that sees helper's body knows that
// it does not keep the address; the others do not. Whichever copy stays, the
// local must be right when the stack moves.
__attribute__((noinline)) inline long viaHelper(long v) {
  long x = v;
  long r = helper(&x, 40);
  return r + x;
}
__attribute__((noinline)) inline long viaKeep(long v) {
  long x = v, *p = nullptr;
  keep(&p, &x);
  deepen(60);
  ++*p;
  deepen(30);
  return x;
}
__attribute__((noinline)) inline long &pick(long &a, long &b, bool first) {
  deepen(20);
  return first ? a : b;
}
__attribute__((noinline)) inline long viaPick(long v) {
  long a = v, b = -v;
  long &r = pick(a, b, v & 1);
  deepen(50);
  r += 5;
  deepen(50);
  return a + b;
}

template <class T> struct Registry {
  static T *head;
  static long count;
  static long add(T *t) {
    static long calls = 100;
    t->next = head;
    head = t;
    ++count;
    return ++calls;
  }
};
template <class T> T *Registry<T>::head;
template <class T> long Registry<T>::count;

struct Item {
  Item *next = nullptr;
  virtual long kind() const { return 1; }
  virtual ~Item() = default;
};
inline Item theItem;

// Instantiated in package lib only.
template <class T> T triple(T v) { return v * 3; }
extern template long triple<long>(long);

// A specialisation is an ordinary function: strong, in package main.
template <class T> long nameOf() { return 0; }
template <> long nameOf<int>();
