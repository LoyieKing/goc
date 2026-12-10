/* Golden: a pointer to the Go caller's stack, received as sptr(T) and kept
 * in C globals while the C frame calls back into Go and the stack moves
 * (docs/language.md §8.5). Storing it into the global `T *` encodes it as a
 * uptr; reading the global back decodes it against the moved stack. At -O0
 * on arm64 the global's page is spilled across the call (GocA64AdrpPair).
 * Each probe returns 0 or the failing line. */
#include "goc.h"
#include <stdint.h>

__go_extern("main.grow") int64_t sps_grow(int64_t n);

typedef struct {
  int64_t *p;
  int64_t n;
} holder_t;

int64_t *sps_last;
holder_t sps_hold;

#define CHECK(c)                                                               \
  do {                                                                         \
    if (!(c))                                                                  \
      return __LINE__;                                                         \
  } while (0)

int64_t sptrstore_probe(sptr(int64_t) p, int64_t depth) {
  sps_last = p;
  sps_hold.p = p + 1;
  sps_hold.n = depth;
  CHECK(sps_grow(depth) > 0);
  /* The stack has moved (main.go checks); the globals followed it. */
  int64_t *a = sps_last;
  int64_t *b = sps_hold.p;
  CHECK(b == a + 1);
  CHECK(a[0] == 5 && b[0] == 6);
  a[0] = 50;
  b[0] = 60;
  sps_last = 0;
  sps_hold.p = 0;
  return 0;
}
