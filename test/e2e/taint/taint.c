/* Frame addresses computed in ways the frame-address fix cannot follow
 * exactly ("tainted": p - x with x unknown, xor, masks, multiplies), kept
 * in registers across a call that moves the stack. After the call each one
 * is written through and the local it points to must see the write. The
 * repair rebases such a value when it lies in the old stack, as Go's
 * adjustpointer does for marked words (docs/design/codegen.md §5). */
#include "goc.h"
#include <stdint.h>

__go_extern("main.grow") int64_t t_grow(int64_t depth);

#define FILL(buf) \
  for (int i = 0; i < 64; i++) \
    buf[i] = i;

/* p - x: a pointer minus an unknown integer. */
int64_t t_sub(int64_t x, int64_t d) {
  volatile int64_t buf[64];
  FILL(buf)
  volatile int64_t *p = (volatile int64_t *)((char *)&buf[63] - x * 8);
  t_grow(d);
  *p = 1000;
  return buf[63 - x] == 1000 ? 0 : 1;
}

/* An unknown integer minus a negated pointer: -(-p) via two subtractions. */
int64_t t_neg(int64_t x, int64_t d) {
  volatile int64_t buf[64];
  FILL(buf)
  uintptr_t n = (uintptr_t)0 - (uintptr_t)&buf[x];
  uintptr_t q = (uintptr_t)0 - n;
  t_grow(d);
  *(volatile int64_t *)q = 2000;
  return buf[x] == 2000 ? 0 : 2;
}

/* xor with a key and back, around the call. */
int64_t t_xor(int64_t x, uint64_t key, int64_t d) {
  volatile int64_t buf[64];
  FILL(buf)
  uintptr_t a = (uintptr_t)&buf[x] ^ key;
  uintptr_t b = a ^ key;
  t_grow(d);
  *(volatile int64_t *)b = 3000;
  return buf[x] == 3000 ? 0 : 3;
}

/* An aligned-down pointer (and with a mask). */
int64_t t_mask(int64_t x, int64_t d) {
  volatile int64_t buf[64] __attribute__((aligned(64)));
  FILL(buf)
  uintptr_t a = ((uintptr_t)&buf[x] + 7) & ~(uintptr_t)7;
  t_grow(d);
  *(volatile int64_t *)a = 4000;
  return buf[x] == 4000 ? 0 : 4;
}

/* Several at once, in a loop: more values than callee-saved registers, so
 * some go to spill slots. */
int64_t t_many(int64_t x, uint64_t key, int64_t d) {
  volatile int64_t buf[64];
  FILL(buf)
  uintptr_t p[8];
  for (int i = 0; i < 8; i++)
    p[i] = ((uintptr_t)&buf[(x + i) & 63] ^ key) ^ key;
  int64_t bad = 0;
  for (int r = 0; r < 4; r++) {
    t_grow(d + r * 7);
    for (int i = 0; i < 8; i++)
      *(volatile int64_t *)p[i] += 1;
  }
  for (int i = 0; i < 8; i++)
    bad |= buf[(x + i) & 63] != ((x + i) & 63) + 4;
  return bad ? 5 : 0;
}

/* An integer that only looks like arithmetic on a pointer: a difference
 * of two addresses must not be moved. */
int64_t t_diff(int64_t x, int64_t d) {
  volatile int64_t buf[64];
  FILL(buf)
  intptr_t diff = (char *)&buf[x] - (char *)&buf[0];
  intptr_t mixed = diff * 3 + x;
  t_grow(d);
  return diff == x * 8 && mixed == x * 25 ? 0 : 6;
}

/* The shape of quickjs's set_date_field: a local array filled by a callee,
 * then a loop that stores call results at a variable index. At -O2 the
 * backend moves &fields[first] through an xmm register into a spill slot,
 * where the frame-address lattice cannot follow it. */
__attribute__((noinline)) int t_fill_fields(double *f, int64_t n) {
  for (int64_t i = 0; i < n; i++)
    f[i] = (double)i;
  return 0;
}

int64_t t_fields(int64_t first, int64_t d) {
  double fields[9];
  int64_t n = 9 - first;
  if (t_fill_fields(fields, 9) < 0)
    return 70;
  for (int64_t i = 0; i < n; i++)
    fields[first + i] = (double)(t_grow(d + i) + 100 + i);
  for (int64_t i = 0; i < first; i++)
    if (fields[i] != (double)i)
      return 71;
  for (int64_t i = first; i < 9; i++)
    if (fields[i] != (double)(101 + i - first))
      return 72;
  return 0;
}

/* Tainted at the machine level. The asm hides x from the optimizer, and the
 * write before the call forces a - x to be computed there, so the backend
 * keeps a frame address minus an unknown integer live across the call. The
 * frame-address lattice cannot follow that; the repair rebases it because it
 * lies in the old stack. x <= y + 63 * 8 keeps a - x inside buf: a value
 * below the old stack is not moved (docs/design/codegen.md §5). The address
 * itself must not reach an asm: the array would go to the shadow stack, which
 * does not move. */
int64_t t_raw(int64_t x, int64_t y, int64_t d) {
  volatile int64_t buf[64];
  FILL(buf)
  uintptr_t a = (uintptr_t)&buf[63];
  __asm__ volatile("" : "+r"(x));
  uintptr_t t = a - (uintptr_t)x;
  *(volatile int64_t *)(t + (uintptr_t)y) = 1000;
  t_grow(d);
  *(volatile int64_t *)(t + (uintptr_t)y) += 8000;
  return buf[63 - (x - y) / 8] == 9000 ? 0 : 8;
}

/* Stack addresses kept as integers in a uintptr_t array that stays in
 * memory (volatile) at every level: exact, tagged in the low bit, offset by a
 * constant, and stored at a runtime index. goc-stackmap puts its words in the
 * frame map (the array never escapes, and every store is 0 or such an
 * address), so copystack moves them. */
int64_t t_uarr(int64_t x, int64_t d) {
  volatile int64_t buf[64];
  FILL(buf)
  volatile uintptr_t u[4];
  u[0] = 0;
  u[1] = (uintptr_t)&buf[x] | 1;
  u[2] = (uintptr_t)&buf[x] + 16;
  u[3] = 0;
  u[(x & 1) ? 3 : 0] = (uintptr_t)&buf[63 - x];
  t_grow(d);
  *(volatile int64_t *)(u[1] & ~(uintptr_t)1) += 100;
  *(volatile int64_t *)(u[2] - 16) += 100;
  *(volatile int64_t *)u[(x & 1) ? 3 : 0] += 1000;
  if (buf[x] != x + 200 || buf[63 - x] != 63 - x + 1000)
    return 10;
  return 0;
}

/* A spill slot shared by registers of different widths. The long doubles (or
 * vectors) live across the first call only, the addresses across the second,
 * so slot coloring gives both the same slots, which are then wider than an
 * address. It is what happened to the end pointer in musl's fmt_fp. */
#define WIDE(name, type, n, code)                                              \
  int64_t name(int64_t x, int64_t d) {                                         \
    volatile int64_t buf[64];                                                  \
    FILL(buf)                                                                  \
    type w[n];                                                                 \
    for (int i = 0; i < n; i++)                                                \
      w[i] = *(volatile type *)&t_wide_in.name[i];                             \
    t_grow(d);                                                                 \
    for (int i = 0; i < n; i++)                                                \
      *(volatile type *)&t_wide_out.name[i] = w[i];                            \
    uintptr_t t[8];                                                            \
    for (int i = 0; i < 8; i++) {                                              \
      int64_t k = x; /* a new unknown each time: eight values, not one */      \
      __asm__ volatile("" : "+r"(k));                                          \
      t[i] = (uintptr_t)&buf[63 - i * 4] - (uintptr_t)k;                       \
    }                                                                          \
    /* No asm on the addresses: the array would leave the stack. */            \
    for (int i = 0; i < 8; i++)                                                \
      *(volatile int64_t *)(t[i] + (uintptr_t)x) += 100;                       \
    t_grow(d + 40);                                                            \
    for (int i = 0; i < 8; i++)                                                \
      *(volatile int64_t *)(t[i] + (uintptr_t)x) += 100;                       \
    for (int i = 0; i < 64; i++)                                               \
      if (buf[i] != i + ((i % 4) == 3 && i >= 35 ? 200 : 0))                   \
        return code;                                                           \
    return 0;                                                                  \
  }

typedef int64_t v2di __attribute__((vector_size(16), aligned(8)));
union t_wide_values {
  long double t_wide80[6];
  v2di t_wide128[8];
  int64_t t_wide64[8];
};
static union t_wide_values t_wide_in, t_wide_out;
WIDE(t_wide64, int64_t, 8, 13)
WIDE(t_wide80, long double, 6, 11)
WIDE(t_wide128, v2di, 8, 12)
