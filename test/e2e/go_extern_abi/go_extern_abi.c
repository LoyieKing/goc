/* Golden: Go strings, slices, interfaces and C structs by value through
 * __go_extern stubs, in both directions. Each call covers one way a C
 * value reaches Go ABIInternal: registers 1:1, a struct packed into one
 * register, x86-64 byval and AAPCS64 indirect copies, sret results, Go
 * stack arguments and results, and a callee that moves the stack under
 * the C frame and its sret buffer. abi_probe returns 0 or the failing line. */
#include "goc.h"
#include <stdint.h>

typedef struct {
  int32_t a, b;
  double d[3];
  bool f;
} big_t; /* 40 bytes; Go never passes the array in registers */
typedef struct {
  int32_t a, b;
} pair32_t; /* one eightbyte in C, two Go registers */
typedef struct {
  float x, y;
} vec2_t;
typedef struct {
  double x, y, z;
} vec3_t; /* AAPCS64 HFA, x86-64 byval / sret */
typedef struct {
  int64_t v[17];
} wide_t; /* a Go stack result */

__go_extern("main.xStrLen") int64_t goc_x_strlen(goc_string s);
__go_extern("main.xStrConst") goc_string goc_x_strconst(int64_t n);
__go_extern("main.xSum") int64_t goc_x_sum(goc_slice b);
__go_extern("main.xGlobal") goc_slice goc_x_global(void);
__go_extern("main.xIface") goc_iface goc_x_iface(void);
__go_extern("main.xIfaceCheck") int64_t goc_x_iface_check(goc_iface v);
__go_extern("main.xBig") big_t goc_x_big(big_t b, int64_t k);
__go_extern("main.xPair") pair32_t goc_x_pair(pair32_t p);
__go_extern("main.xVec") vec2_t goc_x_vec(vec2_t v, float s);
__go_extern("main.xVec3") vec3_t goc_x_vec3(vec3_t v);
__go_extern("main.xMany") int64_t goc_x_many(goc_slice a, goc_slice b, goc_slice c,
                                             goc_slice d, goc_slice e, goc_string s,
                                             int64_t k);
__go_extern("main.xMany2") int64_t goc_x_many2(int64_t a, int64_t b, int64_t c, int64_t d,
                                               int64_t e, int64_t f, int64_t g,
                                               goc_string s);
__go_extern("main.xWide") wide_t goc_x_wide(int64_t seed);
__go_extern("main.xGrowBig") big_t goc_x_growbig(goc_slice b, int64_t depth);
__go_extern("main.xNeg8") int8_t goc_x_neg8(int8_t x);
__go_extern("main.xNot") bool goc_x_not(bool b);
__go_extern("main.xFloatMix") int64_t goc_x_floatmix(int64_t k);

#define CHECK(c)                                                               \
  do {                                                                         \
    if (!(c))                                                                  \
      return __LINE__;                                                         \
  } while (0)

static int eq(const char *a, const char *b, intptr_t n) {
  for (intptr_t i = 0; i < n; i++)
    if (a[i] != b[i])
      return 0;
  return 1;
}

static goc_slice slice(int64_t *p, intptr_t n) {
  goc_slice s = {p, n, n};
  return s;
}

/* csr_base / csr_n are mutable globals, so the compiler must assume the Go
 * calls below may write them: the values read before a call cannot be
 * folded against the ones read after it, and the 17 computed values stay
 * live across the call, where the register allocator parks them in the
 * callee-saved registers the stub has to save (docs/language.md §8.5), so
 * every value must come back unchanged. This covers the integer half
 * (x19-x27, rbx/r12-r15): dropping those saves fails here. It does not
 * pin the float half down — the allocator spills doubles to the frame as
 * readily as it uses d8-d15 — so the generated saves themselves are
 * checked in TestGoExternSavePairsArm64. Returns 0 or the failing line. */
double csr_base = 100.5;
int64_t csr_n = 7;

__attribute__((noinline)) static int csr_probe(void) {
  double b = csr_base;
  double f0 = b + 1, f1 = b + 2, f2 = b + 3, f3 = b + 4;
  double f4 = b + 5, f5 = b + 6, f6 = b + 7, f7 = b + 8;
  int64_t m = csr_n;
  int64_t n0 = m + 1, n1 = m + 2, n2 = m + 3, n3 = m + 4, n4 = m + 5;
  int64_t n5 = m + 6, n6 = m + 7, n7 = m + 8, n8 = m + 9;
  int64_t one[1];
  for (int64_t it = 0; it < 3; it++) {
    one[0] = 1; /* xSum doubles what it reads */
    CHECK(goc_x_sum(slice(one, 1)) == 1);
    CHECK(goc_x_floatmix(it) > 0); /* the Go callee uses F0-F15 itself */
    double e = csr_base;           /* reloaded: not foldable against b */
    int64_t k = csr_n;
    CHECK(f0 == e + 1 && f1 == e + 2 && f2 == e + 3 && f3 == e + 4);
    CHECK(f4 == e + 5 && f5 == e + 6 && f6 == e + 7 && f7 == e + 8);
    CHECK(n0 == k + 1 && n1 == k + 2 && n2 == k + 3 && n3 == k + 4);
    CHECK(n4 == k + 5 && n5 == k + 6 && n6 == k + 7);
    CHECK(n7 == k + 8 && n8 == k + 9);
  }
  return 0;
}

int64_t abi_probe(int64_t depth) {
  /* strings: C stack, rodata, and a static Go string back */
  char msg[] = "hello, goc";
  goc_string s1 = {msg, 10};
  CHECK(goc_x_strlen(s1) == 10);
  goc_string s2 = {"hello, goc", 10};
  CHECK(goc_x_strlen(s2) == 10);
  goc_string w = goc_x_strconst(1);
  CHECK(w.len == 5 && eq(w.ptr, "world", 5));

  /* slices: Go writes through into C stack memory; a Go global back */
  int64_t arr[4] = {1, 2, 3, 4};
  CHECK(goc_x_sum(slice(arr, 4)) == 10);
  CHECK(arr[0] == 2 && arr[3] == 8);
  goc_slice g = goc_x_global();
  CHECK(g.len == 3 && g.cap == 3 && ((int64_t *)g.ptr)[0] == 20 &&
        ((int64_t *)g.ptr)[2] == 40);

  /* an interface goes out and comes back */
  goc_iface v = goc_x_iface();
  CHECK(v.type != 0 && v.data != 0);
  CHECK(goc_x_iface_check(v) == 42);

  /* structs by value */
  big_t b; /* field by field: an initializer is a memset call at -O0 */
  b.a = 1, b.b = 2, b.d[0] = 0.5, b.d[1] = 1.5, b.d[2] = 2.5, b.f = false;
  big_t r = goc_x_big(b, 10);
  CHECK(r.a == 11 && r.b == 4 && r.d[0] == 0.5 && r.d[1] == 1.5 && r.d[2] == 3.0 &&
        r.f);
  CHECK(b.a == 1 && !b.f); /* the caller's copy is untouched */
  pair32_t pin = {7, -3};
  pair32_t p = goc_x_pair(pin);
  CHECK(p.a == -3 && p.b == 8);
  vec2_t vin = {1.5f, -2.0f};
  vec2_t q = goc_x_vec(vin, 2.0f);
  CHECK(q.x == 3.0f && q.y == -4.0f);
  vec3_t uin = {1, 2, 3};
  vec3_t u = goc_x_vec3(uin);
  CHECK(u.x == 3 && u.y == 2 && u.z == 1);

  /* Go registers run out in the middle: whole arguments go to the stack */
  int64_t a1[1] = {1}, a2[2] = {2, 3}, a3[1] = {4}, a4[2] = {5, 6}, a5[1] = {7};
  CHECK(goc_x_many(slice(a1, 1), slice(a2, 2), slice(a3, 1), slice(a4, 2),
                   slice(a5, 1), s2, 100) == 28 + 10 + 100);
  CHECK(goc_x_many2(1, 2, 3, 4, 5, 6, 7, s1) == 28 * 10 + 10);

  /* a Go stack result through sret */
  wide_t wd = goc_x_wide(5);
  for (int i = 0; i < 17; i++)
    CHECK(wd.v[i] == 5 + i);

  /* the callee grows the stack: this frame, gr and the sret buffer move */
  int64_t gr[3] = {1, 2, 3};
  big_t gb = goc_x_growbig(slice(gr, 3), depth);
  CHECK(gr[0] == 101 && gr[1] == 102 && gr[2] == 103);
  CHECK(gb.a == (int32_t)depth && gb.b == -7 && gb.d[1] == 2.5 && gb.f);

  /* small results are extended for C */
  volatile int8_t n = 5;
  CHECK(goc_x_neg8(n) == -5);
  CHECK(goc_x_neg8(-n) == 5);
  volatile bool t = true;
  CHECK(goc_x_not(t) == false && goc_x_not(!t) == true);

  int csr = csr_probe();
  if (csr)
    return csr;
  return 0;
}
