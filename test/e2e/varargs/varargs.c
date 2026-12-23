// Variadic arguments of 16-byte alignment, from frames at every multiple of 8.
#include <stdarg.h>

typedef struct {
  long double d;
  int i;
} S;
typedef struct {
  long a, b, c;
} L;

// The format says what follows: i int, d double, l long double, s S, t L.
__attribute__((noinline)) static long double vsum(const char *f, va_list ap) {
  long double r = 0;
  for (; *f; f++) {
    r *= 10;
    switch (*f) {
    case 'i': r += va_arg(ap, int); break;
    case 'd': r += va_arg(ap, double); break;
    case 'l': r += va_arg(ap, long double); break;
    case 's': {
      S s = va_arg(ap, S);
      r += s.d + s.i;
      break;
    }
    case 't': {
      L t = va_arg(ap, L);
      r += t.a + t.b + t.c;
      break;
    }
    }
  }
  return r;
}
__attribute__((noinline)) static long double sum(const char *f, ...) {
  va_list ap;
  va_start(ap, f);
  long double r = vsum(f, ap);
  va_end(ap);
  return r;
}
// Fixed stack arguments in front.
__attribute__((noinline)) static long double sum9(long a, long b, long c, long d, long e, long g, long h, long double x, const char *f, ...) {
  va_list ap;
  va_start(ap, f);
  long double r = vsum(f, ap);
  va_end(ap);
  return r + a + b + c + d + e + g + h + x;
}

long check(void) {
  S s = {2.0L, 1};
  L t = {1, 1, 2};
  if (sum("l", 7.0L) != 7)
    return 1;
  if (sum("iiiiiiillil", 1, 2, 3, 4, 5, 6, 7, 8.0L, 9.0L, 1, 2.0L) != 12345678912.0L)
    return 2;
  if (sum("lsltdsdl", 1.0L, s, 2.0L, t, 5.0, s, 6.0, 7.0L) != 13245367)
    return 3;
  if (sum9(0, 0, 0, 0, 0, 0, 100, 1000.0L, "ltls", 1.0L, t, 5.0L, s) != 1453 + 1100)
    return 4;
  return 0;
}

long misaligned(void) {
  unsigned long sp;
#if defined(__x86_64__)
  __asm__("mov %%rsp, %0" : "=r"(sp));
#else
  __asm__("mov %0, sp" : "=r"(sp));
#endif
  return sp & 15;
}
