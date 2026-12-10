/* Plain C for the cgo and purego rows of bench/callcost: the shapes of
 * goc/callcost.c, built by the system C compiler (cgo includes this file;
 * purego loads it as a shared library). */
#include <stdint.h>

__attribute__((noinline)) void cc_empty(void) { __asm__ volatile(""); }
__attribute__((noinline)) int64_t cc_int2(int64_t a, int64_t b) { return a + b; }
__attribute__((noinline)) int64_t cc_int6(int64_t a, int64_t b, int64_t c, int64_t d, int64_t e,
                                          int64_t f) {
  return a + b + c + d + e + f;
}
__attribute__((noinline)) int64_t cc_ptr(int64_t *p) { return *p + 1; }
__attribute__((noinline)) double cc_float3(double x, double y, double z) { return x * y + z; }

__attribute__((noinline)) int64_t cc_big(int64_t k) {
  volatile char buf[16384];
  buf[k & 16383] = (char)k;
  return buf[(k + 1) & 16383] + buf[k & 16383];
}

/* C → Go through a function pointer (purego.NewCallback). */
int64_t cc_loop_fn_int2(int64_t n, int64_t (*f)(int64_t, int64_t)) {
  int64_t s = 0;
  for (int64_t i = 0; i < n; i++)
    s = f(s, 1);
  return s;
}

int64_t cc_loop_c_int2(int64_t n) {
  int64_t s = 0;
  for (int64_t i = 0; i < n; i++)
    s = cc_int2(s, 1);
  return s;
}
