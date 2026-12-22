/* Golden for goc --check-stack-stores: C is handed the address of a Go stack
 * variable in a plain T *, which the compiler takes for C memory. main.go
 * runs one function per process; run.sh says which must die, and where. */
#include "goc.h"
#include <stdint.h>

typedef struct {
  int64_t n;
  int64_t *p;
  union {
    int64_t *q;
    int64_t i;
  } u;
} item;

static int64_t *kept;
static item items[2];
static int64_t cell;

/* The mistakes. */
void ss_global(int64_t *p) { kept = p; /* BAD global */ }

void ss_copy(int64_t *p) {
  item it;
  it.n = 1;
  it.p = p;
  it.u.i = 0;
  items[1] = it; /* BAD copy */
}

__attribute__((noinline)) static void put(item *it, int64_t *p) { it->p = p; /* BAD callee */ }
void ss_callee(int64_t *p) { put(&items[0], p + 1); }

/* it's address escapes, so it is on the shadow stack: it does not move. */
item *volatile seen;
void ss_shadow(int64_t *p) {
  item it;
  seen = &it;
  it.p = p; /* BAD shadow */
}

void ss_xchg(int64_t *p) {
  __atomic_exchange_n(&kept, p, __ATOMIC_SEQ_CST); /* BAD xchg */
}

/* All fine: C memory, NULL, the caller's struct on the Go stack, locals. */
void ss_fine(int64_t *p, item *out) {
  item it;
  it.n = 2;
  it.p = p;
  it.u.q = p;
  *out = it;
  out->p = p + 1;
  kept = &cell;
  kept = 0;
  it.p = &cell;
  items[0] = it;
  int64_t x = *p;
  seen = 0;
  items[1].p = &items[0].n;
  items[1].n = x;
}
