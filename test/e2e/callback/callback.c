/* Function pointers across the boundary (include/goc_callback.h):
 * C library code below takes plain C function pointers; Go hands it
 * trampolines that call Go closures, and calls C function pointers back. */
#include "goc_callback.h"
#include <stdint.h>

typedef int64_t (*binop_fn)(int64_t, int64_t);
typedef double (*scale_fn)(double);
typedef void (*fill_fn)(int64_t *buf, int64_t n);
typedef int64_t (*tick_fn)(void);

/* Trampoline tables: 256 binops, 16 of the others. */
GOC_CALLBACKS(binop_cb, 256, "main.binopCall", int64_t, (int64_t a, int64_t b), (a, b))
GOC_CALLBACKS(scale_cb, 16, "main.scaleCall", double, (double x), (x))
GOC_CALLBACKS(fill_cb, 16, "main.fillCall", void, (int64_t *buf, int64_t n), (buf, n))
GOC_CALLBACKS(tick_cb, 16, "main.tickCall", int64_t, (), ())

/* Go calling C function pointers. */
GOC_FNPTR_CALLER(call_binop, int64_t, (int64_t a, int64_t b), (a, b))
GOC_FNPTR_CALLER(call_scale, double, (double x), (x))

static int64_t c_add(int64_t a, int64_t b) { return a + b; }
static int64_t c_mul(int64_t a, int64_t b) { return a * b; }
uintptr_t c_add_ptr(void) { return (uintptr_t)c_add; }
uintptr_t c_mul_ptr(void) { return (uintptr_t)c_mul; }

/* "Library" code: fold with a callback. */
int64_t lib_fold(uintptr_t f, int64_t n) {
  binop_fn fn = (binop_fn)f;
  int64_t acc = 1;
  for (int64_t i = 1; i <= n; i++)
    acc = fn(acc, i);
  return acc;
}

double lib_apply_twice(uintptr_t f, double x) {
  scale_fn fn = (scale_fn)f;
  return fn(fn(x));
}

/* The callback fills a buffer on this C frame's stack. */
int64_t lib_fill_sum(uintptr_t f, int64_t n) {
  int64_t buf[64];
  if (n > 64)
    n = 64;
  ((fill_fn)f)(buf, n); /* writes buf[0..n) */
  int64_t s = 0;
  for (int64_t i = 0; i < n; i++)
    s += buf[i];
  return s;
}

/* Registered once, called later (like JS_NewCFunction). */
static struct {
  tick_fn fn[8];
  int count;
} registry;

int64_t lib_register(uintptr_t f) {
  if (registry.count == 8)
    return -1;
  registry.fn[registry.count] = (tick_fn)f;
  return registry.count++;
}

int64_t lib_fire_all(void) {
  int64_t s = 0;
  for (int i = 0; i < registry.count; i++)
    s += registry.fn[i]();
  return s;
}

void lib_reset(void) { registry.count = 0; }
