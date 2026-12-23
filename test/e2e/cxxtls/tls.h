#pragma once
struct Obj {
  long id, uses = 0;
  Obj *self = this;
  long pad[6] = {1, 2, 3, 4, 5, 6};
  Obj();
  ~Obj();
};
extern thread_local Obj shared;      // dynamic initialisation, other file
extern thread_local long plainShared; // no initialiser to run, other package
inline thread_local long inlineTls = 5;
template <class T> struct PerType {
  static thread_local T v;
};
template <class T> thread_local T PerType<T>::v = 9;
extern "C" void *lib_inline_addr();
extern "C" __thread long c_tls;
extern "C" long made, gone;
