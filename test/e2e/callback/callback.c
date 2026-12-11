/* C library code that takes plain C function pointers. Go hands it
 * cfunc.Func values: trampolines made at run time that call Go closures
 * (cfunc/). Nothing here knows about Go. */
#include <stdint.h>

typedef int64_t (*binop_fn)(int64_t, int64_t);
typedef double (*scale_fn)(double);
typedef void (*fill_fn)(int64_t *buf, int64_t n);
typedef int64_t (*tick_fn)(void);
typedef int64_t (*many_fn)(int64_t, double, int64_t, double, int64_t, double, int64_t, double,
                           int64_t, double, int64_t, double, int64_t, double, int64_t, double,
                           int64_t, double, int64_t, double);
typedef int32_t (*small_fn)(int8_t, uint8_t, int16_t, uint16_t, _Bool, float);

int64_t lib_fold(binop_fn f, int64_t n) {
  int64_t acc = 1;
  for (int64_t i = 1; i <= n; i++)
    acc = f(acc, i);
  return acc;
}

double lib_apply_twice(scale_fn f, double x) { return f(f(x)); }

/* The callback fills a buffer on this C frame's stack. */
int64_t lib_fill_sum(fill_fn f, int64_t n) {
  int64_t buf[64];
  if (n > 64)
    n = 64;
  f(buf, n); /* writes buf[0..n) */
  int64_t s = 0;
  for (int64_t i = 0; i < n; i++)
    s += buf[i];
  return s;
}

/* 10 integers and 10 doubles: some arrive on the stack. */
int64_t lib_many(many_fn f) {
  return f(1, 0.5, 2, 1.5, 3, 2.5, 4, 3.5, 5, 4.5, 6, 5.5, 7, 6.5, 8, 7.5, 9, 8.5, 10, 9.5);
}

/* Narrow types: sign and zero extension both ways. */
int64_t lib_small(small_fn f) { return f(-5, 250, -300, 65000, 1, 2.5f); }

/* Registered once, called later (like JS_NewCFunction). */
static struct {
  tick_fn fn[8];
  int count;
} registry;

int64_t lib_register(tick_fn f) {
  if (registry.count == 8)
    return -1;
  registry.fn[registry.count] = f;
  return registry.count++;
}

int64_t lib_fire_all(void) {
  int64_t s = 0;
  for (int i = 0; i < registry.count; i++)
    s += registry.fn[i]();
  return s;
}

void lib_reset(void) { registry.count = 0; }

/* Go calling a C function pointer: a one-line C caller. */
static int64_t c_mul(int64_t a, int64_t b) { return a * b; }
binop_fn c_mul_ptr(void) { return c_mul; }
int64_t call_binop(binop_fn f, int64_t a, int64_t b) { return f(a, b); }
