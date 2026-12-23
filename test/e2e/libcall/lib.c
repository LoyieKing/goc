/* The library functions the backend calls, as compiler-rt and libm would
 * have them: in another file (in the same one, the backend's call would reach
 * the Go ABI thunk). goc go links neither. Each grows the stack first, and
 * none uses the operation it stands for. */
#include "goc.h"
#include <stdint.h>

__go_extern("main.grow") int64_t lc_grow(int64_t depth);

int64_t lc_depth;

static unsigned __int128 udivmod(unsigned __int128 n, unsigned __int128 d, unsigned __int128 *rem) {
  unsigned __int128 q = 0, r = 0;
  for (int i = 127; i >= 0; i--) {
    r = r << 1 | (n >> i & 1);
    if (r >= d) {
      r -= d;
      q |= (unsigned __int128)1 << i;
    }
  }
  *rem = r;
  return q;
}

__int128 __divti3(__int128 a, __int128 b) {
  lc_grow(lc_depth);
  unsigned __int128 r, q = udivmod(a < 0 ? -(unsigned __int128)a : a, b < 0 ? -(unsigned __int128)b : b, &r);
  return (a < 0) != (b < 0) ? -(__int128)q : (__int128)q;
}

__int128 __modti3(__int128 a, __int128 b) {
  lc_grow(lc_depth);
  unsigned __int128 r;
  udivmod(a < 0 ? -(unsigned __int128)a : a, b < 0 ? -(unsigned __int128)b : b, &r);
  return a < 0 ? -(__int128)r : (__int128)r;
}

double __floattidf(__int128 a) {
  lc_grow(lc_depth);
  return (double)(int64_t)(a >> 64) * 18446744073709551616.0 + (double)(uint64_t)a;
}

/* For the small numbers here. */
double fmod(double x, double y) {
  lc_grow(lc_depth);
  return x - y * (double)(int64_t)(x / y);
}

double floor(double x) {
  lc_grow(lc_depth);
  double t = (double)(int64_t)x;
  return t > x ? t - 1 : t;
}

