/* --shadow-stack (docs/design/shadow-stack.md): C locals whose address
 * escapes live on a per-goroutine stack that does not move.
 *
 * ss_hold keeps the addresses of its own locals in C globals -- a plain
 * pointer and a struct frame linked into a list, the way QuickJS keeps
 * rt->current_stack_frame -- and calls Go. Go grows its stack, then lets
 * another goroutine read and write those locals through the globals: the
 * addresses are the same before and after, and valid on any goroutine while
 * ss_hold's frame lives.
 *
 * ss_panic_frame has a large shadow frame and calls Go, which panics; the
 * panic discards the C frame without its release. 400 rounds of 1 MiB must
 * not fill the 256 MiB pool: the next frame takes the dead frames' space back. */
#include "goc.h"
#include <stdint.h>

__go_extern("main.ssHandoff") int64_t ss_handoff(int64_t mode);
__go_extern("main.ssBoom") void ss_boom(int64_t v);

struct frame {
  struct frame *prev;
  int64_t vals[4];
};

int64_t *ss_shared;
struct frame *ss_top;
uintptr_t ss_addr; /* &local[1] as an integer, recorded before the call */

int64_t ss_hold(int64_t mode) {
  int64_t local[4] = {0, 22, 0, 0};
  struct frame sf;
  sf.prev = ss_top;
  for (int i = 0; i < 4; i++)
    sf.vals[i] = 100 + i;
  ss_top = &sf;
  ss_shared = &local[1];
  ss_addr = (uintptr_t)&local[1];
  int64_t r = ss_handoff(mode);
  /* The other goroutine wrote through both pointers. */
  int64_t ok = local[1] == 23 && sf.vals[3] == 1003 && (uintptr_t)&local[1] == ss_addr;
  ss_top = sf.prev;
  ss_shared = 0;
  return ok ? r : -1;
}

/* Runs on any goroutine while ss_hold is in ss_handoff. */
int64_t ss_peek(void) {
  int64_t v = *ss_shared + ss_top->vals[0] + ss_top->vals[3];
  *ss_shared += 1;
  ss_top->vals[3] = 1003;
  return v;
}

/* Whether &local[1] still is the address ss_hold recorded. */
int64_t ss_same(void) { return (uintptr_t)ss_shared == ss_addr; }

extern void ss_sink(int64_t *p);
int64_t *ss_last;
void ss_sink(int64_t *p) { ss_last = p; }

/* 1 MiB on the shadow stack per call: 400 rounds are 400 MiB. */
int64_t ss_panic_frame(int64_t v) {
  int64_t big[131072];
  big[0] = v;
  big[131071] = v;
  ss_sink(big);
  ss_boom(v);
  return big[0] + big[131071];
}

/* Recursion through Go with a shadow frame per level: every level's local
 * keeps its address while the goroutine stack grows under it. */
int64_t ss_deep(int64_t n) {
  int64_t x = n;
  int64_t *p = &x;
  ss_sink(p);
  uintptr_t before = (uintptr_t)p;
  int64_t r = n > 0 ? ss_handoff(100 + n) : 0;
  if ((uintptr_t)&x != before || ss_last == 0)
    return -1000000;
  return r + x;
}

/* Small static callees with shadow frames, called from a function with one:
 * inlined, two scopes would share a machine frame and the pool would take
 * the caller's live header for a dead frame's ("watermark corrupt" at the
 * caller's release). */
static int64_t ss_inner_a(int64_t v) {
  int64_t a = v;
  ss_sink(&a);
  return *ss_last + 1;
}
static int64_t ss_inner_b(int64_t v) {
  int64_t b[3] = {v, v, v};
  ss_sink(b);
  return ss_last[2] + 2;
}
int64_t ss_nested(int64_t v) {
  int64_t own = v;
  ss_sink(&own);
  int64_t r = 0;
  for (int i = 0; i < 4; i++)
    r += ss_inner_a(v) + ss_inner_b(v);
  ss_sink(&own);
  return r + *ss_last;
}
