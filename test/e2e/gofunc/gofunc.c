/* Golden: Go func values (closures, method values, plain functions) called
 * from C through gofunc(F) function pointers. */
#include <goc.h>

typedef int64_t binop(int64_t, int64_t);
typedef double fop(double);
typedef int64_t many_fn(int64_t, double, int64_t, double, int64_t, double,
                        int64_t, double, int64_t, double, int64_t, double,
                        int64_t, double, int64_t, double, int64_t, double,
                        int64_t, double);
typedef int32_t small_fn(int8_t, uint8_t, int16_t, uint16_t, bool, float);
typedef bool pred(int64_t);
typedef void fill_fn(int64_t *, int64_t);
typedef void thunk(void);

int64_t lib_fold(gofunc(binop) f, int64_t n) {
  int64_t acc = 1;
  for (int64_t i = 1; i <= n; i++)
    acc = f(acc, i);
  return acc;
}

double lib_twice(gofunc(fop) f, double x) { return f(f(x)); }

int64_t lib_many(gofunc(many_fn) f) {
  return f(1, 0.5, 2, 1.5, 3, 2.5, 4, 3.5, 5, 4.5, 6, 5.5, 7, 6.5, 8, 7.5, 9,
           8.5, 10, 9.5);
}

int64_t lib_small(gofunc(small_fn) f) { return f(-5, 250, -300, 65000, true, 2.5f); }

int64_t lib_count(gofunc(pred) p, int64_t n) {
  int64_t c = 0;
  for (int64_t i = 0; i < n; i++)
    if (p(i))
      c++;
  return c;
}

/* A pointer into this frame; the Go callee grows (moves) the stack. */
int64_t lib_fill_sum(gofunc(fill_fn) f, int64_t n) {
  int64_t buf[32];
  for (int i = 0; i < 32; i++)
    buf[i] = 0;
  f(buf, n);
  int64_t s = 0;
  for (int64_t i = 0; i < n; i++)
    s += buf[i];
  return s;
}

/* f stays in this frame across a collection the callee runs. */
int64_t lib_gc(gofunc(binop) f, gofunc(thunk) gc) {
  int64_t a = f(1, 2);
  gc();
  return a + f(3, 4);
}

/* A func value held in a struct, and one returned by Go. */
struct ops {
  gofunc(binop) add;
  int64_t k;
};
int64_t lib_struct(struct ops *o) { return o->add(o->k, 1); }

__go_extern("main.makeAdder") gofunc(binop) go_make_adder(int64_t k);
int64_t lib_made(int64_t k) {
  gofunc(binop) f = go_make_adder(k);
  return f(1, 2);
}

/* Re-entry: the callee calls C, which calls another func value. */
int64_t lib_nested(gofunc(binop) outer, int64_t n) { return lib_fold(outer, n); }

/* Structs by value, Go strings, slices and interfaces (the layouts of
 * __go_extern). */
typedef struct { int32_t a, b; } pair;              /* coerced to one integer */
typedef struct { double x, y; } vec2;               /* SSE pair / HFA */
typedef struct { int64_t a, b, c; } big;            /* sret, byval / indirect */
typedef struct { int8_t tag; double v; int32_t n; } mixed;
typedef pair pair_fn(pair, int64_t);
typedef vec2 vec_fn(vec2, vec2);
typedef big big_fn(big, int64_t);
typedef mixed mixed_fn(mixed);
typedef int64_t str_fn(goc_string, goc_slice);
typedef goc_string strret_fn(int64_t);
typedef goc_iface mk_fn(int64_t);
typedef int64_t use_fn(goc_iface);
typedef gofunc(binop) binop_go; /* the color through a typedef */

int64_t lib_pair(gofunc(pair_fn) f) {
  pair p = f((pair){3, 4}, 10);
  return p.a * 100 + p.b;
}

double lib_vec(gofunc(vec_fn) f) {
  vec2 r = f((vec2){1.5, 2}, (vec2){3, 4.25});
  return r.x * 1000 + r.y;
}

int64_t lib_big(gofunc(big_fn) f) {
  big b = {1, 2, 3};
  big r = f(b, 100);
  return r.a + r.b * 10 + r.c * 100;
}

int64_t lib_mixed(gofunc(mixed_fn) f) {
  mixed m = f((mixed){-3, 2.5, 7});
  return m.tag * 10000 + (int64_t)(m.v * 100) + m.n;
}

int64_t lib_str(gofunc(str_fn) f) {
  int64_t xs[3] = {5, 6, 7}; /* this frame: the slice points into the stack */
  goc_string s = {"hello", 5};
  goc_slice sl = {xs, 3, 3};
  return f(s, sl);
}

int64_t lib_strret(gofunc(strret_fn) f) {
  goc_string s = f(3);
  int64_t sum = 0;
  for (intptr_t i = 0; i < s.len; i++)
    sum += s.ptr[i];
  return sum * 100 + s.len;
}

int64_t lib_iface(gofunc(mk_fn) mk, gofunc(use_fn) use) {
  goc_iface v = mk(21);
  return use(v);
}

int64_t lib_typedef(binop_go f) { return f(2, 3); }
