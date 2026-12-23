/* The backend makes some operations calls of library functions: a division
 * of __int128, its conversion to double, fmod, floor without SSE4.1. The
 * stack can move in such a call like in any other, so the pointers that live
 * across it need a stack map there (SMLibcalls.cpp). Here each of these
 * functions grows the stack first; a pointer into the caller's frame used
 * after the operation must point into the new stack.
 * The functions are in lib.c. */
#include "goc.h"
#include <stdint.h>

extern int64_t lc_depth;

/* p points into the caller's frame. */
__attribute__((noinline)) int64_t lc_use_div(int64_t *p, __int128 a, __int128 b) {
  __int128 q = a / b;
  *p += (int64_t)q;
  __int128 r = a % b;
  *p += (int64_t)r;
  return *p;
}

__attribute__((noinline)) int64_t lc_use_conv(int64_t *p, __int128 a) {
  double d = (double)a;
  *p += (int64_t)(d / 1e20);
  return *p;
}

__attribute__((noinline)) int64_t lc_use_fmod(int64_t *p, double x, double y) {
  double r = __builtin_fmod(x, y);
  *p += (int64_t)r;
  return *p;
}

__attribute__((noinline)) int64_t lc_use_floor(int64_t *p, double x) {
  double r = __builtin_floor(x);
  *p += (int64_t)r;
  return *p;
}

struct lc_ref {
  int64_t tag;
  int64_t *p;
};

__attribute__((noinline)) void lc_fill(struct lc_ref *t, int64_t *x) {
  t->tag = 1;
  t->p = x;
}

/* Each case returns 0, or the number of the check that failed. */
int64_t lc_div(int64_t depth) {
  lc_depth = depth;
  int64_t x = 10;
  int64_t r = lc_use_div(&x, ((__int128)depth << 80) + 1000 * depth + 7, (__int128)1 << 80);
  return x == 10 + depth + 1000 * depth + 7 && r == x ? 0 : 1;
}

int64_t lc_conv(int64_t depth) {
  lc_depth = depth;
  int64_t x = 10;
  int64_t r = lc_use_conv(&x, (__int128)depth * 100000000000000000 * 1000);
  return x == 10 + depth && r == x ? 0 : 2;
}

int64_t lc_fmod(int64_t depth) {
  lc_depth = depth;
  int64_t x = 10;
  int64_t r = lc_use_fmod(&x, 100.0 + depth, 7.0);
  return x == 10 + (100 + depth) % 7 && r == x ? 0 : 3;
}

int64_t lc_floor(int64_t depth) {
  lc_depth = depth;
  int64_t x = 10;
  int64_t r = lc_use_floor(&x, depth + 0.75);
  return x == 10 + depth && r == x ? 0 : 4;
}

/* A pointer read back from a struct in this frame, live across the call. */
int64_t lc_field(int64_t depth) {
  lc_depth = depth;
  int64_t x = 10;
  struct lc_ref t;
  lc_fill(&t, &x);
  int64_t *p = t.p;
  double d = (double)((__int128)depth << 70);
  *p += (int64_t)(d / 1180591620717411303424.0);
  return x == 10 + depth ? 0 : 5;
}
