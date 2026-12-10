/* malloc / free for the --no-fast-stack-alloca build (goc go links no libc),
 * on the Go heap through gomalloc.go, which counts the live blocks. Under
 * --fast-stack-alloca nothing calls them. */
#include "goc.h"
#include <stddef.h>
#include <stdint.h>

__go_extern("main.goMalloc") int64_t go_malloc(int64_t n);
__go_extern("main.goFree") void go_free(int64_t p);

void *malloc(size_t n) { return (void *)(uintptr_t)go_malloc((int64_t)n); }

void free(void *p) {
  if (p)
    go_free((int64_t)(uintptr_t)p);
}
