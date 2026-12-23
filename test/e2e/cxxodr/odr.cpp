#include "odr.h"

template <> long nameOf<int>() { return 32; }

void keep(long **slot, long *p) {
  deepen(10);
  *slot = p;
}

typedef long (*Fn)(long);
extern "C" long odr_run(long v) {
  return viaHelper(v) + viaKeep(v) + viaPick(v);
}
extern "C" Fn odr_address() { return &viaHelper; }
extern "C" void *odr_vtable() { return *(void **)&theItem; }
extern "C" long odr_add() { return Registry<Item>::add(new Item); }
extern "C" void *odr_head() { return &Registry<Item>::head; }
extern "C" long odr_count() {
  long n = 0;
  for (Item *i = Registry<Item>::head; i; i = i->next)
    n += i->kind();
  return n * 100 + Registry<Item>::count;
}
extern "C" long odr_triple(long v) { return triple(v); }
