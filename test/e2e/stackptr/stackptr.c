/* A stack pointer passed as a stack argument.
 *
 * The ninth pointer argument of put() goes on the stack on amd64 (six
 * integer registers) and on arm64 (eight). It points into the caller's
 * frame. put() has a large frame, so on a fresh goroutine its prologue
 * grows the stack before the body reads the argument: the caller's map
 * at the call must mark that outgoing word, or the copy leaves it
 * pointing at the old stack.
 */
#include "goc.h"

__attribute__((noinline)) long put(long *a, long *b, long *c, long *d, long *e,
                                   long *f, long *g, long *h, long *dst) {
  volatile long big[512];
  for (int i = 0; i < 512; i++)
    big[i] = i;
  *dst = 4242;
  return *a + *b + *c + *d + *e + *f + *g + *h + big[7];
}

long stackptr_put(int k) {
  long buf[8];
  /* keep scalar: this test is about the pointer, not SSE on the Go stack */
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (int i = 0; i < 8; i++)
    buf[i] = i;
  long one = 1;
  long s = put(&one, &one, &one, &one, &one, &one, &one, &one, &buf[k & 7]);
  return buf[k & 7] == 4242 ? s : -1;
}
