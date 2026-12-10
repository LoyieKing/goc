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

/* A pointer argument into the caller's (Go) frame, used after a call that
 * grows the stack. On arm64 such an argument has no anchor slot: the frame
 * fix rebases the callee-saved register (argkeep_loop) or the spill slot
 * (argkeep_press: eleven values live across the calls) that holds it. */
__attribute__((noinline)) long grow(long x) {
  volatile long big[512];
  for (int i = 0; i < 512; i++)
    big[i] = i + x;
  return big[x & 511] - x;
}

__attribute__((noinline)) long sink11(long a, long b, long c, long d, long e, long f,
                                      long g, long h, long i, long j, long k) {
  return a + b + c + d + e + f + g + h + i + j + k;
}

long argkeep_loop(long *p, long n) {
  long s = 0;
  for (long i = 0; i < n; i++) {
    s += grow(i);
    p[i & 3] += 1;
  }
  return s;
}

long argkeep_press(long *p, long a, long b, long c, long d, long e, long f) {
  long g = a * b, h = c * d, i = e * f, j = a + f, k = b + e;
  long r = grow(a);
  r += sink11(a, b, c, d, e, f, g, h, i, j, k);
  p[2] = r;
  return r + a + b + c + d + e + f + g + h + i + j + k;
}
