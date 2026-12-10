#include "goc.h"

static __attribute__((noinline)) void touch(volatile char *p, int n) {
  for (int i = 0; i < n; i++)
    p[i] = (char)~i;
}

/* The address of a block bumped here (a different object from a.c). */
__attribute__((noinline)) long dynpool_inner(int n) {
  char *buf = __builtin_alloca(n);
  touch(buf, n);
  return (long)buf;
}
