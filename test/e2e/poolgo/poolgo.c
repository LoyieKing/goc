/* --fast-stack-alloca from many goroutines at once: each goroutine bumps
 * its own pool (docs/design/runtime.md §5). Every frame fills its alloca
 * and VLA blocks with a pattern unique to the goroutine and depth, calls Go
 * (which yields, grows the stack and collects), recurses, and checks the
 * pattern afterwards. With one pool for the process, another goroutine's
 * allocations and releases would land in the same bytes. Under
 * --no-fast-stack-alloca each goroutine has a chain of malloc blocks
 * instead (gomalloc.c). */
#include "goc.h"
#include <stdint.h>

__go_extern("main.pgYield") int64_t pg_yield(int64_t id, int64_t depth);
__go_extern("main.pgBoom") void pg_boom(int64_t v);
__go_extern("main.pgWait") void pg_wait(void);

static int64_t pattern(int64_t id, int64_t depth, int64_t i) {
  return (id << 32) ^ (depth << 20) ^ i;
}

static int64_t check(volatile int64_t *p, int64_t n, int64_t id, int64_t depth) {
  int64_t bad = 0;
  for (int64_t i = 0; i < n; i++)
    bad += p[i] != pattern(id, depth, i);
  return bad;
}

/* Returns the number of corrupted words seen at this depth and below. */
int64_t pg_work(int64_t id, int64_t depth, int64_t n) {
  int64_t words = n + (id % 7);
  volatile int64_t *a = __builtin_alloca(words * 8);
  for (int64_t i = 0; i < words; i++)
    a[i] = pattern(id, depth, i);
  int64_t bad = 0;
  {
    volatile int64_t vla[n + depth];
    for (int64_t i = 0; i < n + depth; i++)
      vla[i] = pattern(id, depth + 1000, i);
    pg_yield(id, depth);
    if (depth > 0)
      bad += pg_work(id, depth - 1, n);
    bad += check(vla, n + depth, id, depth + 1000);
  }
  pg_yield(id, depth);
  return bad + check(a, words, id, depth);
}

/* Allocates, then panics through Go: the goroutine keeps its pool with the
 * dead frame's block on it. */
int64_t pg_panic(int64_t id, int64_t n) {
  volatile int64_t *a = __builtin_alloca(n * 8);
  for (int64_t i = 0; i < n; i++)
    a[i] = pattern(id, 99, i);
  pg_boom(id);
  return check(a, n, id, 99);
}

/* Allocates, then waits in Go until every goroutine of the round is here:
 * all of them hold a table entry at once. */
int64_t pg_hold(int64_t id, int64_t n) {
  volatile int64_t *a = __builtin_alloca(n * 8);
  for (int64_t i = 0; i < n; i++)
    a[i] = pattern(id, 77, i);
  pg_wait();
  return check(a, n, id, 77);
}
