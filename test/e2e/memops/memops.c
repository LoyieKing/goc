/* memcpy and the like without a definition: goc go adds them. The functions
 * here call them directly, or make clang do it (struct copies too large to
 * expand in place). */
#include <stddef.h>
#include <stdint.h>

void *memcpy(void *, const void *, size_t);
void *memmove(void *, const void *, size_t);
void *memset(void *, int, size_t);
int memcmp(const void *, const void *, size_t);
int bcmp(const void *, const void *, size_t);

void mo_cpy(void *d, void *s, int64_t n) { memcpy(d, s, n); }
void mo_move(void *d, void *s, int64_t n) { memmove(d, s, n); }
void mo_set(void *d, int c, int64_t n) { memset(d, c, n); }
int mo_cmp(void *d, void *s, int64_t n) { return memcmp(d, s, n); }
int mo_bcmp(void *d, void *s, int64_t n) { return bcmp(d, s, n); }

typedef struct {
  int64_t v[200];
} big;

big mo_big(big *p, int64_t i) {
  big r = {0};
  if (i >= 0) {
    r = *p;
    r.v[i] = -1;
  }
  return r;
}
