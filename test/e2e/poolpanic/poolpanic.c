/* --fast-stack-alloca and panics through C frames (docs/language.md §8.6).
 *
 * Each call below allocates 1 MiB from the 256 MiB pool and then calls Go,
 * which panics (or calls runtime.Goexit) past it. The frame never returns,
 * so its release never runs. main.go repeats this a few hundred times: the
 * pool must take the dead frames' space back, or it is exhausted after 16.
 * keep() holds its own block across such a panic below it and checks that
 * the block survives and that it can still allocate. */
#include "goc.h"
#include <stdint.h>

__go_extern("main.boom") void pp_boom(int64_t v);
__go_extern("main.recurse") int64_t pp_recurse(int64_t n);

static void fill(volatile unsigned char *p, int64_t n, unsigned char v) {
  for (int64_t i = 0; i < n; i += 4096)
    p[i] = v;
  p[n - 1] = v;
}

static int64_t check(volatile unsigned char *p, int64_t n, unsigned char v) {
  for (int64_t i = 0; i < n; i += 4096)
    if (p[i] != v)
      return 0;
  return p[n - 1] == v;
}

/* Allocates, then a Go callee panics: this frame is discarded. */
int64_t pp_alloc_panic(int64_t n, int64_t v) {
  unsigned char *buf = __builtin_alloca(n);
  fill(buf, n, (unsigned char)v);
  pp_boom(v);
  return check(buf, n, (unsigned char)v);
}

/* A VLA in a loop whose second round panics. */
int64_t pp_vla_panic(int64_t n, int64_t v) {
  int64_t s = 0;
  for (int64_t r = 0; r < 3; r++) {
    unsigned char vla[n];
    fill(vla, n, (unsigned char)(v + r));
    s += vla[0];
    if (r == 1)
      pp_boom(v);
  }
  return s;
}

/* Deeper: two C frames with allocations under the panic. */
__attribute__((noinline)) int64_t pp_mid(int64_t n, int64_t v) {
  unsigned char *b = __builtin_alloca(n / 2);
  fill(b, n / 2, (unsigned char)v);
  return pp_alloc_panic(n / 2, v) + b[0];
}

int64_t pp_deep(int64_t n, int64_t v) {
  unsigned char *a = __builtin_alloca(n);
  fill(a, n, (unsigned char)v);
  return pp_mid(n, v) + a[0];
}

/* A live frame keeps its block while Go below it recovers panics from C
 * frames that allocated (main.recurse calls pp_alloc_panic in a loop). */
int64_t pp_keep(int64_t n, int64_t rounds) {
  unsigned char *mine = __builtin_alloca(n);
  fill(mine, n, 0x5a);
  int64_t got = pp_recurse(rounds);
  if (!check(mine, n, 0x5a))
    return -1;
  unsigned char *more = __builtin_alloca(n);
  fill(more, n, 0x33);
  if (!check(mine, n, 0x5a) || !check(more, n, 0x33))
    return -2;
  return got;
}
