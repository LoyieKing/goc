// strlen and memchr 16 bytes at a time; musl's go by 8. Both read whole
// aligned blocks, which never cross into another page.
#include <stddef.h>
#include <stdint.h>

typedef unsigned char block __attribute__((vector_size(16), may_alias));

// One bit (amd64) or four (arm64) for each byte of a block that is c.
#ifdef __aarch64__
#include <arm_neon.h>
#define SHIFT 2
static inline uint64_t equal(const block *p, block c) {
  return vget_lane_u64(vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8((uint8x16_t)(*p == c)), 4)), 0);
}
#else
#define SHIFT 0
static inline uint64_t equal(const block *p, block c) { return (unsigned)__builtin_ia32_pmovmskb128((char __attribute__((vector_size(16))))(*p == c)); }
#endif

size_t strlen(const char *s) {
  const block *p = (const block *)((uintptr_t)s & -16);
  const block zero = {0};
  uint64_t m = equal(p, zero) >> (((uintptr_t)s & 15) << SHIFT);
  if (m)
    return __builtin_ctzll(m) >> SHIFT;
  while (!(m = equal(++p, zero)))
    ;
  return (const char *)p + (__builtin_ctzll(m) >> SHIFT) - s;
}

void *memchr(const void *s, int c, size_t n) {
  if (!n)
    return 0;
  const block *p = (const block *)((uintptr_t)s & -16);
  const block want = (block){0} + (unsigned char)c;
  size_t skip = (uintptr_t)s & 15;
  uint64_t m = equal(p, want) >> (skip << SHIFT);
  size_t at = 0;
  if (!m) {
    at = 16 - skip;
    while (at < n && !(m = equal(++p, want)))
      at += 16;
    if (at >= n)
      return 0;
  }
  at += __builtin_ctzll(m) >> SHIFT;
  return at < n ? (char *)s + at : 0;
}
