/* Hardware faults in C (docs/language.md §8.6). A nil dereference becomes
 * Go's runtime error panic, whatever frame shape the faulting function has:
 * a small leaf, a leaf with locals and saved registers, a function that
 * calls, a leaf under other C frames, after the stack has moved. A fault at
 * a wild address is fatal, as in Go. */
#include "goc.h"
#include <stdint.h>

__go_extern("main.grow") int64_t f_grow(int64_t depth);

int64_t f_leaf(int64_t *p) { return *p + 1; }

void f_store(int64_t *p, int64_t v) { *p = v; }

int64_t f_leaf_frame(int64_t *p, int64_t n) {
  volatile int64_t buf[16];
  for (int i = 0; i < 16; i++)
    buf[i] = i + n;
  return buf[n & 15] + *p;
}

/* Enough live values to need the callee-saved registers. */
int64_t f_leaf_regs(int64_t *p, int64_t n) {
  int64_t a = n * 3, b = n * 5, c = n * 7, d = n * 11, e = n * 13, f = n * 17;
  int64_t g = n * 19, h = n * 23, i = n * 29, j = n * 31, k = n * 37, l = n * 41;
  for (int64_t r = 0; r < n; r++) {
    a += b ^ r; b += c ^ a; c += d ^ b; d += e ^ c; e += f ^ d; f += g ^ e;
    g += h ^ f; h += i ^ g; i += j ^ h; j += k ^ i; k += l ^ j; l += a ^ k;
  }
  return *p + a + b + c + d + e + f + g + h + i + j + k + l;
}

int64_t f_nonleaf(int64_t *p, int64_t n) {
  int64_t g = f_grow(n);
  return *p + g;
}

__attribute__((noinline)) int64_t f_inner(int64_t *p) { return *p * 3; }

int64_t f_nested(int64_t *p, int64_t n) {
  int64_t local = n;
  int64_t g = f_grow(n);
  return f_inner(p) + g + local;
}

struct node {
  struct node *next;
  int64_t v;
};

/* Walks off the end of a list: the fault is a read through a pointer
 * loaded from memory, in a loop. */
int64_t f_walk(struct node *n, int64_t steps) {
  int64_t s = 0;
  for (int64_t i = 0; i < steps; i++) {
    s += n->v;
    n = n->next;
  }
  return s;
}

int64_t f_ok(int64_t n) { return f_grow(n) + n; }
