#include "../odr.h"

template long triple<long>(long);

long helper(long *p, int n) {
  if (n)
    return helper(p, n - 1);
  *p += 1;
  return *p;
}

typedef long (*Fn)(long);
extern "C" long lib_odr(long v) {
  return viaHelper(v) + viaKeep(v) + viaPick(v);
}
extern "C" Fn lib_address() { return &viaHelper; }
extern "C" void *lib_vtable() { return *(void **)&theItem; }
extern "C" long lib_add() { return Registry<Item>::add(new Item); }
extern "C" void *lib_head() { return &Registry<Item>::head; }
extern "C" long lib_name() { return nameOf<int>(); }
