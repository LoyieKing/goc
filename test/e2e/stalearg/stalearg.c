/* Go stack pointers that reach C through memory rather than a register: by
 * value structs (in registers, in memory, behind a hidden pointer), stack
 * arguments, and pointer vectors made from them. Each is used after the Go
 * stack has moved (grow), so a copy kept in a register, a spill slot or a
 * vector across the call must have been corrected. */
#include <stdint.h>

typedef struct { int64_t a; int64_t *p; int64_t b[8]; int64_t *q; } big;
typedef struct { int64_t *p; } one;
typedef struct { int64_t a; int64_t *p; } two;
typedef struct { int64_t *p[4]; int64_t n; int64_t *q[4]; int64_t *r; } fan;

__attribute__((noinline)) static int grow(int n) {
  volatile char b[256];
  b[n & 255] = (char)n;
  return n <= 0 ? b[0] : grow(n - 1) + 1;
}

int64_t sa_big(big v) { int64_t h = *v.p + *v.q; grow(40); ++*v.p; ++*v.q; return h; }
int64_t sa_big2(big v) { grow(40); ++*v.p; ++*v.q; return v.a; }
int64_t sa_one(one v) { int64_t h = *v.p; grow(40); ++*v.p; return h; }
int64_t sa_two(two v) { int64_t h = *v.p; grow(40); ++*v.p; return h; }
int64_t sa_ptr(int64_t *p) { int64_t h = *p; grow(40); ++*p; return h; }
int64_t sa_late(int64_t a, int64_t b, int64_t c, int64_t d, int64_t e, int64_t f,
                int64_t g, two v, int64_t *z) {
  int64_t h = *v.p + *z;
  grow(40);
  ++*v.p;
  ++*z;
  return h + a + b + c + d + e + f + g;
}

/* At -O2 and up the same pointer stored in neighbouring fields becomes a
 * vector splat that is live across grow. */
fan sa_fan(big v) {
  fan r;
  r.p[0] = v.p; r.p[1] = v.p; r.p[2] = v.p; r.p[3] = v.p;
  grow(24);
  r.n = *v.p;
  r.q[0] = v.p; r.q[1] = v.p; r.q[2] = v.p; r.q[3] = v.p;
  r.r = v.q;
  return r;
}

/* C to C: a struct of one pointer on the stack is an integer to the back end.
 * The caller's map has to list the word, also where the struct is only handed
 * on (sa_mid) or comes from memory the caller did not declare (sa_at). */
typedef struct { one in; } nest;
__attribute__((noinline)) static int64_t sa_last(int64_t a, int64_t b, int64_t c, int64_t d,
                                                 int64_t e, int64_t f, one v, int64_t n, two w,
                                                 nest z) {
  grow(40);
  ++*v.p;
  ++*w.p;
  ++*z.in.p;
  grow(40);
  ++*v.p;
  ++*w.p;
  ++*z.in.p;
  return a + b + c + d + e + f + n + w.a;
}
__attribute__((noinline)) static int64_t sa_mid(int64_t a, int64_t b, int64_t c, int64_t d,
                                                int64_t e, int64_t f, one v, int64_t n, two w,
                                                nest z) {
  int64_t r = sa_last(f, e, d, c, b, a, v, n, w, z);
  grow(8);
  return r + sa_last(a, b, c, d, e, f, z.in, n, w, (nest){v});
}
__attribute__((noinline)) static int64_t sa_at(const one *v, const two *w, const nest *z) {
  return sa_last(1, 2, 3, 4, 5, 6, *v, 7, *w, *z);
}
int64_t sa_pass(one v, two w) {
  int64_t x = 0;
  nest z = {{&x}};
  int64_t r = sa_mid(1, 2, 3, 4, 5, 6, v, 7, w, z) + sa_at(&v, &w, &z);
  return r == 3 * (28 + w.a) && x == 6;
}
