// The program's own operator new and delete: every form ends here, also those
// used in package lib.
#include "../new.h"
#include "goc.h"

static long pool[1000];
static long used, news, deletes;

void *operator new(size_t n) {
  ++news;
  long *p = pool + used;
  used += (long)(n + 15) / 16 * 2;
  return p;
}
void operator delete(void *p) noexcept { ++deletes; }

// A pointer the optimizer knows nothing about, so it cannot drop the pair of
// new and delete, as C++ allows.
template <class T> static T *kept(T *p) {
  __asm__ volatile("" : "+r"(p));
  return p;
}

static bool inPool(void *p) { return p >= pool && p < pool + 1000; }

extern "C" long user_forms() {
  int *a = kept(new int(1));
  int *b = kept(new int[10]);
  int *c = kept(new (std::nothrow) int(3));
  struct alignas(128) Wide { char c[128]; };
  Wide *w = kept(new Wide);
  if (!inPool(a) || !inPool(b) || !inPool(c) || !inPool(w) || (__UINTPTR_TYPE__)w % 128)
    return __LINE__;
  if (news != 4)
    return __LINE__;
  delete a;
  delete[] b;
  delete c;
  delete w;
  return deletes == 4 ? 0 : __LINE__;
}
extern "C" bool user_owns(void *p) { return inPool(p); }
extern "C" long user_deletes() { return deletes; }

// And its own answer to a pure virtual call: a Go panic.
extern "C" {
__go_extern("main.onPure") void go_on_pure(void);
void __cxa_pure_virtual() { go_on_pure(); }
}
struct Abstract {
  Abstract() { call(); }
  __attribute__((noinline)) void call() { f(); }
  virtual void f() = 0;
};
struct Concrete : Abstract {
  void f() override {}
};
extern "C" void user_pure() { Concrete c; }
