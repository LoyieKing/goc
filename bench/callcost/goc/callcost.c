/* The goc side of bench/callcost: the same shapes as harness/gocases.go,
 * compiled by goc go -O2 and called from Go through the ABIInternal thunks;
 * cc_loop_go_int2 calls Go back through a __go_extern stub. */
#include "goc.h"
#include <stdint.h>

__attribute__((noinline)) void cc_empty(void) { __asm__ volatile(""); }
__attribute__((noinline)) int64_t cc_int2(int64_t a, int64_t b) { return a + b; }
__attribute__((noinline)) int64_t cc_int6(int64_t a, int64_t b, int64_t c, int64_t d, int64_t e,
                                          int64_t f) {
  return a + b + c + d + e + f;
}
__attribute__((noinline)) int64_t cc_ptr(int64_t *p) { return *p + 1; }
__attribute__((noinline)) double cc_float3(double x, double y, double z) { return x * y + z; }

/* 16 KiB frame: on a fresh goroutine the prologue runs morestack. */
__attribute__((noinline)) int64_t cc_big(int64_t k) {
  volatile char buf[16384];
  buf[k & 16383] = (char)k;
  return buf[(k + 1) & 16383] + buf[k & 16383];
}

__go_extern("goc.local/callcost/harness.GoInt2")
int64_t go_int2(int64_t a, int64_t b);

/* C → Go: n calls through the stub. */
int64_t cc_loop_go_int2(int64_t n) {
  int64_t s = 0;
  for (int64_t i = 0; i < n; i++)
    s = go_int2(s, 1);
  return s;
}

/* C → C floor for the callback rows. */
int64_t cc_loop_c_int2(int64_t n) {
  int64_t s = 0;
  for (int64_t i = 0; i < n; i++)
    s = cc_int2(s, 1);
  return s;
}
