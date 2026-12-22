/* Golden: every pointer a C function gets in a register survives a stack
 * move in the function's own prologue. main.go runs on a runtime that moves
 * the stack at almost every prologue (test/stackmove.sh). The addresses are
 * those of a Go caller's stack object and of C result buffers: C locals
 * whose address escapes are on the shadow stack and never move. */
#include "goc.h"
#include "keep.h"
#include <stdint.h>

#define NOINLINE __attribute__((noinline))
#define CHECK(c)                                                               \
  do {                                                                         \
    if (!(c))                                                                  \
      return __LINE__;                                                         \
  } while (0)

typedef struct {
  int64_t a, b, c;
} trip;
typedef struct {
  double x, y;
} hfa2;
typedef struct {
  int64_t *p;
  int64_t n;
} view; /* AAPCS64: [2 x i64], a pointer in an integer register */

__go_extern("main.xSum") int64_t goc_x_sum(goc_slice b);
__go_extern("main.xMany") int64_t goc_x_many(goc_slice a, goc_slice b, goc_slice c,
                                             goc_slice d, goc_slice e, goc_string s,
                                             int64_t k);
__go_extern("main.xGrowBig") trip goc_x_grow_big(goc_slice b, int64_t depth);

/* A call: a small leaf function has no stack check, so it moves nothing. */
int64_t sm_calls;
NOINLINE static void tick(void) { *(volatile int64_t *)&sm_calls = 1; }

/* The result buffer comes in x8 on arm64, in rdi on x86-64; x0 holds n. */
NOINLINE static trip mk(int64_t n, int64_t *p) {
  tick();
  trip t;
  t.a = n;
  t.b = p[0];
  t.c = p[1];
  return t;
}

NOINLINE static trip mk_wide(int64_t a, int64_t b, int64_t c, int64_t d, int64_t e,
                             int64_t f, int64_t g, int64_t *p) {
  tick();
  trip t;
  t.a = a + b + c + d;
  t.b = e + f + g;
  t.c = p[1];
  return t;
}

NOINLINE static goc_slice slice(int64_t *p, intptr_t n) {
  tick();
  goc_slice s;
  s.ptr = p;
  s.len = s.cap = n;
  return s;
}

/* Arguments after a small struct and after floats still count. */
NOINLINE static int64_t view_at(view v, int64_t *q, int64_t i) {
  tick();
  return v.p[i] + q[i] + v.n;
}
NOINLINE static int64_t view_odd(int64_t i, view v, int64_t *q) {
  tick();
  return v.p[i] + q[i] + v.n;
}
NOINLINE static int64_t view_split(int64_t a, int64_t b, int64_t c, int64_t d, int64_t e,
                                   int64_t f, int64_t g, view v, int64_t *q) {
  tick();
  return a + b + c + d + e + f + g + v.p[1] + v.n + q[1];
}
/* x86-64: the struct itself is in the caller's outgoing area (byval);
 * arm64: a pointer to the caller's copy. */
NOINLINE static int64_t slice_at(goc_slice s, int64_t i) {
  tick();
  return ((int64_t *)s.ptr)[i] + s.len;
}
NOINLINE static int64_t after_hfa(hfa2 h, double d, int64_t *q) {
  tick();
  return (int64_t)(h.x + h.y + d) + q[1];
}

/* C may keep a small integer in a pointer (QuickJS's `void *opaque`). Go's
 * stack copier throws on one unless invalidptr=0 (cmd/goc/toolexec.go). */
NOINLINE static int64_t opaque_len(void *opaque, int64_t *q) {
  tick();
  return (int64_t)(intptr_t)opaque + q[0];
}

/* The probes twice: p declared sptr, and p a bare T *, which is allowed as
 * long as C keeps it in its frames. */
#define PROBE(n) n
#define PARAM sptr(int64_t) p
#include "stackmove_probes.inc"
#undef PROBE
#undef PARAM
#define PROBE(n) n##_bare
#define PARAM int64_t *p
#include "stackmove_probes.inc"

/* sp points into the function's own array and is spilled. sp-- with the two
 * loads becomes one ldp that writes its base back on arm64 (QuickJS's
 * rqsort). */
#ifdef __aarch64__
#define SPILL_ALL()                                                            \
  __asm__ volatile("" ::: "x19", "x20", "x21", "x22", "x23", "x24", "x25",     \
                   "x26", "x27")
#else
#define SPILL_ALL() __asm__ volatile("" ::: "rbx", "r12", "r13", "r14", "r15")
#endif
NOINLINE static int64_t leaf(int64_t v) {
  tick();
  return v & 1;
}
int64_t (*volatile sm_leaf)(int64_t) = leaf;
/* Read from memory: an integer argument could be a pointer in disguise, and
 * what is computed from it is repaired, with whatever is spilled next to it. */
volatile int sm_n = 100;
volatile int64_t sm_k[5] = {1, 2, 3, 4, 5};
int64_t sm_worklist(void) {
  int64_t n = sm_n, a = sm_k[0], b = sm_k[1], c = sm_k[2], d = sm_k[3], e = sm_k[4];
  struct {
    int64_t lo, n;
    int depth;
  } st[40], *sp = st;
  int64_t (*f)(int64_t) = sm_leaf;
  int64_t s1 = 0, s2 = 0, s3 = 0, s4 = 0, s5 = 0, s6 = 0;
  sp->lo = 0;
  sp->n = n;
  sp->depth = 0;
  sp++;
  while (sp > st) {
    sp--;
    int64_t lo = sp->lo, m = sp->n;
    int depth = sp->depth;
    while (m > 1) {
      int64_t half = m >> 1;
      SPILL_ALL();
      s1 = (s1 ^ f(lo)) + a;
      SPILL_ALL();
      s2 = (s2 ^ f(lo + half)) + b;
      SPILL_ALL();
      s3 = (s3 ^ f(m)) + c;
      SPILL_ALL();
      s4 = (s4 ^ f(half)) + d;
      SPILL_ALL();
      s5 = (s5 ^ f(lo)) + e;
      SPILL_ALL();
      s6 += s1 ^ s2;
      sp->lo = lo + half;
      sp->n = m - half;
      sp->depth = ++depth;
      sp++;
      m = half;
    }
    s6 += lo + depth;
  }
  return s1 + s2 + s3 + s4 + s5 + s6;
}

/* Locals and results that another translation unit works on (keep.c). */
NOINLINE static int format(char *out, const char *fmt, ...) {
  char buf[64];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  for (int i = 0; i <= n; i++)
    out[i] = buf[i];
  return n;
}
int64_t sm_keep(int64_t rounds) {
  static const char want[] = "at <eval> (<input>:1:4)";
  for (int64_t i = 1; i <= rounds; i++) {
    char got[64];
    CHECK(format(got, want) == sizeof want - 1);
    for (size_t k = 0; k < sizeof want; k++)
      CHECK(got[k] == want[k]);
    big b = keep_mk(i);
    for (int k = 0; k < 8; k++)
      CHECK(b.v[k] == i + k);
    CHECK(keep_sum(b, 2) == 8 * i + 28 + 16);
  }
  return 0;
}
