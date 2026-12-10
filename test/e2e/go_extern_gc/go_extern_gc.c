/* Golden: a Go callee imported with __go_extern runs the GC, grows the
 * goroutine stack and lets it shrink again while C frames are below it.
 * The C frame keeps a pointer into its own stack array and a pointer the
 * Go caller passed into its stack array, and uses both after every call. */
#include "goc.h"
#include <stdint.h>

__go_extern("main.go_extern_churn")
int64_t goc_x_churn(int64_t n);

static int64_t moves;

/* How many times a gcprobe frame saw its own stack move. */
int64_t gcprobe_moves(void) { return __atomic_load_n(&moves, __ATOMIC_RELAXED); }

int64_t gcprobe(int64_t *out, int64_t rounds) {
  int64_t local[16];
  for (int i = 0; i < 16; i++)
    local[i] = i;
  int64_t *lp = &local[3];
  /* An integer copy of the address, in memory: the stack copy rebases lp
   * but copies this word as is. volatile keeps the compiler from folding
   * the comparison below (both sides come from &local[3]) and from keeping
   * the value in a callee-saved register, which the frame fix rebases. */
  volatile uintptr_t at = (uintptr_t)lp;
  int64_t acc = 0;
  for (int64_t r = 0; r < rounds; r++) {
    acc += goc_x_churn(r);
    if ((uintptr_t)lp != at) {
      __atomic_fetch_add(&moves, 1, __ATOMIC_RELAXED);
      at = (uintptr_t)lp;
    }
    *lp += 1;
    out[r & 3] += 1;
  }
  return acc + local[3];
}
