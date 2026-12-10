/* Golden: a Go panic (and runtime.Goexit) raised in Go code that C called
 * through __go_extern unwinds through the C frames to a Go frame that
 * recovers (docs/language.md §8.6). The C frames are abandoned: nothing
 * after the call in them runs. */
#include "goc.h"
#include <stdint.h>

__go_extern("main.boom") int64_t pnc_boom(int64_t n, int64_t *slot);

int64_t pnc_entered, pnc_left;

/* One C frame: a local array the Go callee writes through. */
int64_t through_c(int64_t n) {
  int64_t local[8];
  for (int i = 0; i < 8; i++)
    local[i] = n + i;
  __atomic_fetch_add(&pnc_entered, 1, __ATOMIC_RELAXED);
  int64_t r = pnc_boom(n, &local[n & 7]); /* may panic */
  __atomic_fetch_add(&pnc_left, 1, __ATOMIC_RELAXED);
  return r + local[n & 7];
}

/* Two C frames between the Go caller and the panicking Go callee. */
__attribute__((noinline)) static int64_t inner(int64_t n) {
  int64_t pad[4] = {1, 2, 3, n};
  return through_c(n) + pad[n & 3];
}
int64_t through_c2(int64_t n) { return inner(n) + 1; }

/* Calls into through_c that never got back to it. */
int64_t pnc_abandoned(void) {
  return __atomic_load_n(&pnc_entered, __ATOMIC_RELAXED) -
         __atomic_load_n(&pnc_left, __ATOMIC_RELAXED);
}
