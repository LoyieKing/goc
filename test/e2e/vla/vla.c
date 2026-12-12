/* Variable-length arrays: clang brackets each one with stacksave /
 * stackrestore, which goc lowers to goc_dynsave / goc_dynrestore on the
 * function's dynamic-alloca scope (pool or malloc, --[no-]fast-stack-alloca).
 */
#include "goc.h"

static __attribute__((noinline)) void opaque(void *p) { __asm__ volatile("" : : "r"(p) : "memory"); }

/* Element types wider than a byte: count * sizeof(T). */
long vla_sum(int n) {
  int a[n];
  double d[n];
  for (int i = 0; i < n; i++) {
    a[i] = i;
    d[i] = 0.5 * i;
  }
  opaque(a);
  opaque(d);
  long s = 0;
  for (int i = 0; i < n; i++)
    s += a[i] + (long)(2 * d[i]);
  return s;
}

/* A VLA in a loop is released every iteration: iters * size is more than
 * the pool's first segment. Returns how many iterations saw the first one's address
 * (all of them with the pool; any count with malloc). */
long vla_loop(int iters, int size) {
  char *first = 0;
  long same = 0;
  for (int i = 0; i < iters; i++) {
    char buf[size];
    buf[0] = (char)i;
    buf[size - 1] = (char)i;
    opaque(buf);
    if (!first)
      first = buf;
    same += buf == first;
    if (buf[0] != (char)i || buf[size - 1] != (char)i)
      return -1;
  }
  return same;
}

/* Nested scopes: the inner VLA ends before the outer one. */
long vla_nested(int n) {
  long s = 0;
  char outer[n];
  for (int i = 0; i < n; i++)
    outer[i] = 1;
  for (int k = 0; k < 4; k++) {
    char inner[n + k];
    for (int i = 0; i < n + k; i++)
      inner[i] = 2;
    opaque(inner);
    for (int i = 0; i < n + k; i++)
      s += inner[i];
  }
  opaque(outer);
  for (int i = 0; i < n; i++)
    s += outer[i];
  return s; /* 2 * (4n + 6) + n */
}

/* Larger than the pool limit (-goc-shadow-stack-max) and than heap.c's arena: FATAL, never returns. */
long vla_exhaust(int n) {
  char big[n];
  opaque(big);
  return big[0];
}

/* Each level holds a VLA across a call that may grow (move) the goroutine
 * stack; the VLA is not on that stack, so its contents survive. */
long vla_deep(int depth, int n) {
  long a[n];
  for (int i = 0; i < n; i++)
    a[i] = depth * 1000 + i;
  long below = depth > 0 ? vla_deep(depth - 1, n) : 0;
  long s = 0;
  for (int i = 0; i < n; i++)
    s += a[i] - depth * 1000;
  return below + s;
}

/* Over-aligned VLAs and alloca (64, 4096 and 256 bytes): goc_dynalloc's
 * storage is 16-byte aligned, the lowering asks for more and rounds up.
 * Returns the number of misaligned or clobbered arrays. */
typedef struct {
  _Alignas(64) unsigned char c[64];
} line64;

static long fill_check(unsigned char *p, long n, unsigned char v, int fill) {
  long bad = 0;
  for (long i = 0; i < n; i++) {
    if (fill)
      p[i] = (unsigned char)(v + i);
    else
      bad += p[i] != (unsigned char)(v + i);
  }
  return bad != 0;
}

long vla_aligned(int n) {
  long bad = 0;
  for (int k = 1; k <= 3; k++) {
    line64 lines[n + k];
    char page[n * 16 + k] __attribute__((aligned(4096)));
    unsigned char *a = __builtin_alloca_with_align((unsigned long)n * 8 + 1, 256 * 8);
    bad += ((unsigned long)lines & 63) != 0;
    bad += ((unsigned long)page & 4095) != 0;
    bad += ((unsigned long)a & 255) != 0;
    fill_check((unsigned char *)lines, (long)sizeof lines, 1, 1);
    fill_check((unsigned char *)page, n * 16 + k, 2, 1);
    fill_check(a, (long)n * 8 + 1, 3, 1);
    opaque(lines);
    opaque(page);
    opaque(a);
    bad += fill_check((unsigned char *)lines, (long)sizeof lines, 1, 0);
    bad += fill_check((unsigned char *)page, n * 16 + k, 2, 0);
    bad += fill_check(a, (long)n * 8 + 1, 3, 0);
  }
  return bad;
}
