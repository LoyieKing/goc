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

/* ---- By-value structs, several results, variadic functions ---- */
#include "goc.h"

typedef struct { int32_t a, b; } pair;              /* one integer register */
typedef struct { double x, y; } vec2;               /* SSE / HFA */
typedef struct { int64_t a; double b; } mixed;      /* INTEGER + SSE / two x */
typedef struct { int64_t a, b, c; double d; } big;  /* memory / indirect, sret */
typedef struct { float a, b, c, d; } quad;          /* packed SSE / HFA of 4 */
typedef struct { int32_t v[5]; } arr5;              /* Go: never in registers */
typedef struct { uint8_t a; int16_t b; float c; } small3;
typedef struct { int64_t *p; int64_t n; } span;     /* a pointer field */
typedef struct { int32_t i; double d; } two;        /* func() (int32, float64) */
typedef struct { int64_t a, b, c; } three;          /* func() (int64, int64, int64) */

typedef pair (*pair_fn)(pair, int64_t);
typedef vec2 (*vec2_fn)(vec2, vec2);
typedef mixed (*mixed_fn)(mixed);
typedef big (*big_fn)(big, int64_t);
typedef quad (*quad_fn)(quad);
typedef int64_t (*arr5_fn)(arr5, int64_t);
typedef small3 (*small3_fn)(small3);
typedef int64_t (*span_fn)(span);
typedef two (*two_fn)(int32_t);
typedef three (*three_fn)(int64_t);
typedef int64_t (*crowd_fn)(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t,
                            int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t,
                            pair, vec2, big);
typedef goc_string (*str_fn)(goc_string);
typedef int64_t (*slice_fn)(goc_slice);
typedef int64_t (*va_fn)(int32_t, ...);
typedef double (*vamix_fn)(const char *, ...);

int64_t lib_pair(pair_fn f) {
  pair p = f((pair){3, -4}, 10);
  return p.a * 1000 + p.b;
}
double lib_vec2(vec2_fn f) {
  vec2 v = f((vec2){1.5, 2.5}, (vec2){10, 20});
  return v.x * 1000 + v.y;
}
double lib_mixed(mixed_fn f) {
  mixed m = f((mixed){7, 0.25});
  return (double)m.a + m.b;
}
/* The result buffer is on this frame: the callback moves the stack. */
int64_t lib_big(big_fn f) {
  big b = f((big){1, 2, 3, 4.5}, 100);
  return b.a + b.b * 10 + b.c * 100 + (int64_t)(b.d * 1000);
}
double lib_quad(quad_fn f) {
  quad q = f((quad){1, 2, 3, 4});
  return q.a + q.b * 10 + q.c * 100 + q.d * 1000;
}
int64_t lib_arr5(arr5_fn f) { return f((arr5){{1, 2, 3, 4, 5}}, 1000); }
int64_t lib_small3(small3_fn f) {
  small3 s = f((small3){200, -3000, 1.25f});
  return (int64_t)s.a * 1000000 + (int64_t)s.b * 10 + (int64_t)(s.c * 4);
}
/* The span points into this frame; the callback moves the stack first. */
int64_t lib_span(span_fn f) {
  int64_t buf[16];
  for (int i = 0; i < 16; i++)
    buf[i] = i;
  int64_t r = f((span){buf, 16});
  int64_t s = 0;
  for (int i = 0; i < 16; i++)
    s += buf[i];
  return r * 10000 + s; /* the callback doubled each element */
}
double lib_two(two_fn f) {
  two t = f(21);
  return t.i + t.d;
}
int64_t lib_three(three_fn f) {
  three t = f(5);
  return t.a * 100 + t.b * 10 + t.c;
}
/* 16 integers, then structs: some on the C stack, some on the Go stack. */
int64_t lib_crowd(crowd_fn f) {
  return f(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, (pair){100, 200},
           (vec2){0.5, 0.25}, (big){1000, 2000, 3000, 0.125});
}
int64_t lib_str(str_fn f) {
  goc_string r = f((goc_string){"hello, goc", 10});
  int64_t s = r.len;
  for (intptr_t i = 0; i < r.len; i++)
    s = s * 31 + (unsigned char)r.ptr[i];
  return s;
}
int64_t lib_slice(slice_fn f) {
  int64_t buf[8]; /* not = {...}: that is a memcpy call at -O0 */
  for (int i = 0; i < 8; i++)
    buf[i] = i + 1;
  int64_t r = f((goc_slice){buf, 8, 8});
  return r * 1000 + buf[0] + buf[7]; /* the callback negated the ends */
}
int64_t lib_va(va_fn f) { return f(12, 1L, 2L, 3L, 4L, 5L, 6L, 7L, 8L, 9L, 10L, 11L, 12L); }
double lib_vamix(vamix_fn f) {
  int64_t local = 42;
  /* 10 integer-class and 10 double arguments: both spill to the stack. */
  return f("idpidpidpidpiddddddd", 1, 0.5, &local, 2, 1.5, &local, 3, 2.5, &local, 4, 3.5, &local, 5,
           4.5, 5.5, 6.5, 7.5, 8.5, 9.5);
}
