/* A callee writes a stack pointer into a field of its caller's stack
 * struct (docs/language.md §8.4).
 *
 * The caller's frame map has to cover that field even though the caller
 * never stores a stack pointer there itself: an out-parameter fill(&t, &x),
 * an sret result, an element of a local array of structs, a nested struct,
 * a struct reached through another struct, and an Go callee filling the
 * struct. Go grows the stack (main.grow) while the field holds the pointer;
 * the caller then reads and writes through it. */
#include "goc.h"
#include <stdint.h>

struct ref {
  int64_t tag;
  int64_t *p;
  int64_t pad;
  int64_t *q;
};

struct outer {
  int64_t k;
  struct ref in;
  int64_t *direct;
};

struct ctx {
  struct ref *out;
  int64_t n;
};

__go_extern("main.grow") int64_t of_grow(int64_t depth);
__go_extern("main.goFill") void of_go_fill(struct ref *t, int64_t *x);

__attribute__((noinline)) void of_fill(struct ref *t, int64_t *x, int64_t *y) {
  t->tag = 7;
  t->p = x;
  t->pad = 0;
  t->q = y;
}

__attribute__((noinline)) struct ref of_make(int64_t *x, int64_t *y) {
  struct ref r = {1, x, 0, y};
  return r;
}

__attribute__((noinline)) void of_fill_all(struct ref *rs, int64_t n, int64_t *xs) {
  for (int64_t i = 0; i < n; i++) {
    rs[i].tag = i;
    rs[i].p = &xs[i];
    rs[i].q = &xs[n - 1 - i];
  }
}

__attribute__((noinline)) void of_via_ctx(struct ctx *c, int64_t *x) {
  c->out->p = x;
  c->out->q = x;
}

__attribute__((noinline)) void of_fill_outer(struct outer *o, int64_t *x) {
  of_fill(&o->in, x, x);
  o->direct = x;
}

/* Each case returns 0, or the number of the check that failed. */
int64_t of_out_param(int64_t depth) {
  int64_t x = 10, y = 20;
  struct ref t;
  of_fill(&t, &x, &y);
  of_grow(depth);
  *t.p += 1;
  *t.q += 2;
  if (x != 11 || y != 22)
    return 1;
  return t.tag == 7 ? 0 : 2;
}

int64_t of_sret(int64_t depth) {
  int64_t x = 30, y = 40;
  struct ref t = of_make(&x, &y);
  of_grow(depth);
  *t.p += 1;
  *t.q += 2;
  return x == 31 && y == 42 ? 0 : 3;
}

int64_t of_array(int64_t depth) {
  int64_t xs[6];
  for (int i = 0; i < 6; i++)
    xs[i] = i;
  struct ref rs[6];
  of_fill_all(rs, 6, xs);
  of_grow(depth);
  int64_t s = 0;
  for (int i = 0; i < 6; i++)
    *rs[i].p += 100;
  for (int i = 0; i < 6; i++)
    s += *rs[i].q;
  if (s != 600 + 15)
    return 4;
  for (int i = 0; i < 6; i++)
    if (xs[i] != 100 + i)
      return 5;
  return 0;
}

int64_t of_nested(int64_t depth) {
  int64_t x = 50;
  struct outer o;
  o.k = 3;
  of_fill_outer(&o, &x);
  of_grow(depth);
  *o.in.p += 1;
  *o.in.q += 1;
  *o.direct += 1;
  return x == 53 ? 0 : 6;
}

int64_t of_ctx(int64_t depth) {
  int64_t x = 60;
  struct ref t;
  t.p = t.q = 0;
  struct ctx c;
  c.out = &t;
  c.n = 1;
  of_via_ctx(&c, &x);
  of_grow(depth);
  *t.p += 1;
  *c.out->q += 1;
  return x == 62 ? 0 : 7;
}

int64_t of_go(int64_t depth) {
  int64_t x = 70;
  struct ref t;
  t.p = t.q = 0;
  of_go_fill(&t, &x);
  of_grow(depth);
  *t.p += 1;
  return x == 71 && t.tag == 9 ? 0 : 8;
}

/* Small structs travel in registers: returned (the caller stores the
 * registers into its local), passed by value (the callee stores them into
 * its own local), and copied out of the caller's struct by the callee. */
struct small {
  int64_t *p;
  int64_t tag;
};

__attribute__((noinline)) struct small of_small_make(int64_t *x) {
  struct small r = {x, 5};
  return r;
}

__attribute__((noinline)) int64_t of_small_use(struct small v, int64_t depth) {
  of_grow(depth);
  *v.p += 1;
  return v.tag;
}

__attribute__((noinline)) int64_t of_small_copy(struct small *from, int64_t depth) {
  struct small mine = *from;
  of_grow(depth);
  *mine.p += 1;
  return mine.tag;
}

int64_t of_small_ret(int64_t depth) {
  int64_t x = 80;
  struct small t = of_small_make(&x);
  of_grow(depth);
  *t.p += 1;
  return x == 81 && t.tag == 5 ? 0 : 10;
}

int64_t of_small_byval(int64_t depth) {
  int64_t x = 90;
  struct small t;
  t.p = &x;
  t.tag = 5;
  if (of_small_use(t, depth) != 5)
    return 11;
  return x == 91 ? 0 : 12;
}

int64_t of_small_copy_out(int64_t depth) {
  int64_t x = 100;
  struct small t;
  t.p = &x;
  t.tag = 5;
  if (of_small_copy(&t, depth) != 5)
    return 13;
  return x == 101 ? 0 : 14;
}

/* A pointer-typed out parameter, read back by a callee. */
__attribute__((noinline)) int64_t of_read_back(int64_t **pp, int64_t depth) {
  int64_t *p = *pp;
  of_grow(depth);
  *p += 1;
  return 0;
}

int64_t of_ptr_out(int64_t depth) {
  int64_t x = 110;
  int64_t *p = &x;
  of_read_back(&p, depth);
  return x == 111 ? 0 : 15;
}

/* The struct lives on across a loop of calls that grow the stack. */
int64_t of_loop(int64_t depth) {
  int64_t x = 0, y = 0;
  struct ref t;
  of_fill(&t, &x, &y);
  for (int i = 0; i < 8; i++) {
    of_grow(depth + i * 3);
    *t.p += 1;
    *t.q += 2;
  }
  return x == 8 && y == 16 ? 0 : 9;
}

/* Stack structs that point to each other: the address of x is two and three
 * loads away from the parameter (a lambda that captured a lambda). The callee
 * keeps the pointers it read in registers across the calls. */
struct in1 {
  int64_t *x;
  int64_t k;
};
struct in2 {
  int64_t k;
  struct in1 *a;
};
struct in3 {
  struct in2 *b;
};

__attribute__((noinline)) int64_t of_read_deep(const struct in3 *c, int64_t depth) {
  struct in2 *b = c->b;
  struct in1 *a = b->a;
  int64_t *x = a->x, s = 0;
  for (int i = 0; i < 4; i++) {
    of_grow(depth + i * 3);
    *x += 1;
    s += a->k + b->k;
  }
  return s;
}

int64_t of_deep(int64_t depth) {
  int64_t x = 120;
  struct in1 a = {&x, 1};
  struct in2 b = {10, &a};
  struct in3 c = {&b};
  if (of_read_deep(&c, depth) != 44)
    return 16;
  return x == 124 ? 0 : 17;
}

/* The callee gets a pointer that its caller read from such a struct; in
 * of_deep_by_value inside a struct in registers. (The callee writes to *a so
 * that LLVM does not pass a->x instead of a.) */
__attribute__((noinline)) static int64_t of_read_in1(struct in1 *a, int64_t depth) {
  int64_t *x = a->x;
  for (int i = 0; i < 4; i++) {
    of_grow(depth + i * 3);
    *x += 1;
  }
  a->k += 1;
  return a->k;
}

__attribute__((noinline)) int64_t of_pass_on(const struct in3 *c, int64_t depth) {
  return of_read_in1(c->b->a, depth) + c->b->k;
}

int64_t of_deep_pass(int64_t depth) {
  int64_t x = 130;
  struct in1 a = {&x, 1};
  struct in2 b = {10, &a};
  struct in3 c = {&b};
  if (of_pass_on(&c, depth) != 12)
    return 18;
  return x == 134 ? 0 : 19;
}

__attribute__((noinline)) static int64_t of_read_in2(struct in2 b, int64_t depth) {
  int64_t *x = b.a->x;
  for (int i = 0; i < 4; i++) {
    of_grow(depth + i * 3);
    *x += 1;
  }
  b.a->k += 1;
  return b.a->k + b.k;
}

__attribute__((noinline)) int64_t of_pass_value(const struct in3 *c, int64_t depth) {
  return of_read_in2(*c->b, depth);
}

int64_t of_deep_by_value(int64_t depth) {
  int64_t x = 140;
  struct in1 a = {&x, 1};
  struct in2 b = {10, &a};
  struct in3 c = {&b};
  if (of_pass_value(&c, depth) != 12)
    return 20;
  return x == 144 ? 0 : 21;
}
