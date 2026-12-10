/* --fast-stack-alloca: one goc_dynalloc pool per goroutine, whichever
 * object bumps it.
 *
 * outer() (this file) bumps the pool, then calls inner() (b.c, another
 * object), which bumps it again. With one pool, inner's block starts right
 * after outer's and inner's 32-byte frame header: the gap is outer's size
 * rounded up to 16, plus 32. With a pool per object the two addresses are
 * unrelated.
 */
#include "goc.h"

long dynpool_inner(int n);

static __attribute__((noinline)) void fill(volatile char *p, int n) {
  for (int i = 0; i < n; i++)
    p[i] = (char)i;
}

long dynpool_gap(int n, int m) {
  char *buf = __builtin_alloca(n);
  fill(buf, n);
  return dynpool_inner(m) - (long)buf;
}

/* Both calls return, so both see the same watermark. */
long dynpool_rewinds(int n) {
  return dynpool_inner(n) - dynpool_inner(n + 32);
}
