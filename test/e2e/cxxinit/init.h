#pragma once
#include "goc.h"
extern "C" void dep_note(long id);
extern "C" {
__go_extern("main.initGo") void init_go(long v);
}
inline void note(long id) { dep_note(id); }
struct Noted {
  long id;
  explicit Noted(long id) : id(id) { note(id); }
};
struct Table {
  long v;
  explicit Table(long v) : v(v * 10) {}
};
extern Table table[3];

// One instance and one construction in a program, whoever includes this.
inline Noted once(23);
template <int N> struct Tmpl {
  static Noted member;
};
template <int N> Noted Tmpl<N>::member(N);
