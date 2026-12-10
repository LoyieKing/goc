/* Golden: C functions that return a struct through a hidden sret pointer
 * and grow the stack before they finish writing it. The sret buffer is in
 * the caller's frame, so it moves; every write after the growth must land
 * in the new frame (at -O0 the pointer lives in a slot goc-stackmap adds,
 * at -O2 in goc-reanchor's arganchor). Each probe runs on a fresh
 * goroutine (main.go), so the first deep() call grows its stack. */
#include "goc.h"
#include <stdint.h>

typedef struct {
  int64_t a, b, c;
} trip;

__attribute__((noinline)) static int64_t deep(int64_t n) {
  volatile char buf[256];
  buf[n & 255] = (char)n;
  return n <= 0 ? buf[0] : deep(n - 1) + 1;
}

/* Fields written before and after the growth. */
__attribute__((noinline)) static trip mk(int64_t n) {
  trip t;
  t.a = n;
  t.b = deep(n);
  t.c = 2 * n;
  return t;
}

/* -O0 copies a named local into the sret buffer (llvm.memcpy) at return. */
__attribute__((noinline)) static trip mk_copy(int64_t n) {
  trip t; /* not = {0}: that is a memset call at -O0 */
  t.c = 0;
  t.a = n;
  t.b = deep(n);
  t.c = 3 * n;
  return t;
}

/* An sret function whose own result comes from another sret call. */
__attribute__((noinline)) static trip mk_nested(int64_t n) {
  trip t = mk(n);
  t.c += deep(n);
  return t;
}

/* A pointer out-parameter: the callee stores a stack address in the
 * caller's pointer local. */
__attribute__((noinline)) static void get(int64_t **out, int64_t *p) { *out = p; }

int64_t sret_probe(int64_t n) {
  trip t = mk(n);
  if (t.a != n || t.b != n || t.c != 2 * n)
    return 1;
  return 0;
}

int64_t sret_copy_probe(int64_t n) {
  trip t = mk_copy(n);
  if (t.a != n || t.b != n || t.c != 3 * n)
    return 2;
  return 0;
}

int64_t sret_nested_probe(int64_t n) {
  trip t = mk_nested(n);
  if (t.a != n || t.b != n || t.c != 3 * n)
    return 3;
  return 0;
}

int64_t out_probe(int64_t n) {
  int64_t x = 7;
  int64_t *q;
  get(&q, &x);
  deep(n);
  if (q != &x || *q != 7)
    return 4;
  return 0;
}
