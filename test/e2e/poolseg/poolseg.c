/* The --fast-stack-alloca pool grows in segments (docs/design/shadow-stack.md
 * §6): a 16 MiB first segment, then segments twice the size, up to
 * -goc-shadow-stack-max (1 GiB by default) in all. Each function below
 * makes the pool cross segment boundaries a different way; main.go checks
 * the contents, and that what is popped is really given back (the loops
 * would otherwise pass the limit and FATAL). */
#include "goc.h"
#include <stdint.h>

__go_extern("main.boom") void ps_boom(int64_t v);
__go_extern("main.recurse") int64_t ps_recurse(int64_t rounds);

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

/* Each level holds n bytes across the deeper ones. Returns depth + 1. */
int64_t ps_deep(int64_t depth, int64_t n) {
  unsigned char a[n];
  fill(a, n, (unsigned char)depth);
  int64_t ok = depth > 0 ? ps_deep(depth - 1, n) : 0;
  return ok + check(a, n, (unsigned char)depth);
}

static __attribute__((noinline)) int64_t ps_inner(int64_t n, int64_t v) {
  unsigned char b[n];
  fill(b, n, (unsigned char)v);
  return check(b, n, (unsigned char)v);
}

/* Holds most of the first segment; every call of ps_inner then needs the
 * next segment and pops it on return (the spare serves after the first
 * time). Returns rounds + 1. */
int64_t ps_boundary(int64_t hold, int64_t n, int64_t rounds) {
  unsigned char h[hold];
  fill(h, hold, 7);
  int64_t s = 0;
  for (int64_t r = 0; r < rounds; r++)
    s += ps_inner(n, r);
  return s + check(h, hold, 7);
}

/* One frame, three VLAs: the header stays in the first segment, later VLAs
 * go to a new one; the return pops back across. Returns 3. */
int64_t ps_span(int64_t n) {
  unsigned char a[n];
  fill(a, n, 1);
  unsigned char b[n];
  fill(b, n, 2);
  unsigned char c[n];
  fill(c, n, 3);
  return check(a, n, 1) + check(b, n, 2) + check(c, n, 3);
}

/* A VLA per round (goc_dynsave / goc_dynrestore): each round's VLA starts a
 * segment the restore must pop. Returns rounds + 1. */
int64_t ps_rounds(int64_t hold, int64_t n, int64_t rounds) {
  unsigned char h[hold];
  fill(h, hold, 9);
  int64_t s = 0;
  for (int64_t r = 0; r < rounds; r++) {
    unsigned char v[n];
    fill(v, n, (unsigned char)r);
    s += check(v, n, (unsigned char)r);
  }
  return s + check(h, hold, 9);
}

/* depth + 1 frames of n bytes each, then a Go panic (or Goexit) past all of
 * them: the next allocation pops the dead frames and their segments. */
int64_t ps_deep_panic(int64_t depth, int64_t n, int64_t v) {
  unsigned char a[n];
  fill(a, n, (unsigned char)v);
  if (depth == 0)
    ps_boom(v);
  else
    ps_deep_panic(depth - 1, n, v);
  return a[0];
}

/* A live frame keeps its bytes (across two segments) while Go below it
 * recovers panics from deep C frames. Returns rounds + 1. */
int64_t ps_keep(int64_t n, int64_t rounds) {
  unsigned char k[n];
  fill(k, n, 5);
  int64_t got = ps_recurse(rounds);
  return got + check(k, n, 5);
}
