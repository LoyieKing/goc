/* malloc / free for the --no-fast-stack-alloca build, and the memset that
 * -O2 makes of vla.c's fill loops (goc go links no libc). A stack allocator: free must release the newest live block, which
 * is the order goc_dynrestore and goc_dynrelease walk their chain in.
 * vla_heap_check reports blocks still live, or -1 after an out-of-order free.
 */
#include <stddef.h>
#include "goc.h"

#define ARENA (1 << 20)
static _Alignas(16) char arena[ARENA];
static size_t top;     /* bytes in use */
static long live, bad; /* live blocks; out-of-order or foreign frees */

/* Each block: payload, then its 16-byte footer {start offset}. */
void *malloc(size_t n) {
  size_t start = top, need = ((n + 15) & ~(size_t)15) + 16;
  if (n > ARENA || need > ARENA - top)
    return NULL;
  top += need;
  *(size_t *)(arena + top - 16) = start;
  live++;
  return arena + start;
}

void free(void *p) {
  if (!p)
    return;
  if (live == 0 || top < 16 || (char *)p != arena + *(size_t *)(arena + top - 16)) {
    bad++;
    return;
  }
  top = (size_t)((char *)p - arena);
  live--;
}

void *memset(void *d, int c, size_t n) {
  volatile char *p = d; /* volatile: not itself turned into a memset call */
  while (n--)
    *p++ = (char)c;
  return d;
}

long vla_heap_check(void) { return bad ? -1 : live; }
