// The memory functions a C compiler calls on its own: clang turns a struct
// assignment or an initializer of more than a few hundred bytes into
// memcpy / memset, and a chain of == into memcmp. goc has no libc, so goc go
// compiles this file into a package that uses one of them and defines none
// (GOC_<name> selects it). A package's own definition always wins.
//
// The functions are leaves with small frames. -fno-builtin keeps their loops
// from being turned back into calls to themselves.
typedef __SIZE_TYPE__ size_t;
typedef unsigned char v32 __attribute__((vector_size(32), aligned(1), may_alias));
typedef unsigned char v16 __attribute__((vector_size(16), aligned(1), may_alias));
typedef unsigned long long u64 __attribute__((aligned(1), may_alias));
typedef unsigned int u32 __attribute__((aligned(1), may_alias));
typedef unsigned short u16 __attribute__((aligned(1), may_alias));

// Up to 32 bytes: everything is read before anything is written, so the
// ranges may overlap.
#define SMALL_MOVE(d, s, n)                                                    \
  do {                                                                         \
    if (n >= 16) {                                                             \
      v16 a = *(const v16 *)s, b = *(const v16 *)(s + n - 16);                 \
      *(v16 *)d = a, *(v16 *)(d + n - 16) = b;                                 \
    } else if (n >= 8) {                                                       \
      u64 a = *(const u64 *)s, b = *(const u64 *)(s + n - 8);                  \
      *(u64 *)d = a, *(u64 *)(d + n - 8) = b;                                  \
    } else if (n >= 4) {                                                       \
      u32 a = *(const u32 *)s, b = *(const u32 *)(s + n - 4);                  \
      *(u32 *)d = a, *(u32 *)(d + n - 4) = b;                                  \
    } else if (n >= 2) {                                                       \
      u16 a = *(const u16 *)s, b = *(const u16 *)(s + n - 2);                  \
      *(u16 *)d = a, *(u16 *)(d + n - 2) = b;                                  \
    } else if (n) {                                                            \
      *d = *s;                                                                 \
    }                                                                          \
  } while (0)

#ifdef GOC_memcpy
void *memcpy(void *restrict dst, const void *restrict src, size_t n) {
  unsigned char *d = dst;
  const unsigned char *s = src;
  if (n <= 32) {
    SMALL_MOVE(d, s, n);
    return dst;
  }
  // The last 32 bytes may overlap the ones before.
  size_t i = 0;
  for (; i < n - 32; i += 32)
    *(v32 *)(d + i) = *(const v32 *)(s + i);
  *(v32 *)(d + n - 32) = *(const v32 *)(s + n - 32);
  return dst;
}
#endif

#ifdef GOC_memmove
void *memmove(void *dst, const void *src, size_t n) {
  unsigned char *d = dst;
  const unsigned char *s = src;
  if (n <= 32) {
    SMALL_MOVE(d, s, n);
    return dst;
  }
  if ((size_t)d - (size_t)s >= n) { // dst is not inside src: upwards
    v32 last = *(const v32 *)(s + n - 32);
    for (size_t i = 0; i < n - 32; i += 32) {
      v32 x = *(const v32 *)(s + i);
      *(v32 *)(d + i) = x;
    }
    *(v32 *)(d + n - 32) = last;
    return dst;
  }
  v32 first = *(const v32 *)s;
  for (size_t i = n; i > 32; i -= 32) {
    v32 x = *(const v32 *)(s + i - 32);
    *(v32 *)(d + i - 32) = x;
  }
  *(v32 *)d = first;
  return dst;
}
#endif

#ifdef GOC_memset
void *memset(void *dst, int c, size_t n) {
  unsigned char *d = dst;
  if (n < 16) {
    unsigned long long x = (unsigned char)c * 0x0101010101010101ull;
    if (n >= 8) {
      *(u64 *)d = x, *(u64 *)(d + n - 8) = x;
    } else if (n >= 4) {
      *(u32 *)d = (unsigned)x, *(u32 *)(d + n - 4) = (unsigned)x;
    } else {
      for (; n; n--)
        d[n - 1] = (unsigned char)c;
    }
    return dst;
  }
  v16 x = (v16){0} + (unsigned char)c;
  for (size_t i = 0; i < n - 16; i += 16)
    *(v16 *)(d + i) = x;
  *(v16 *)(d + n - 16) = x;
  return dst;
}
#endif

#if defined(GOC_memcmp) || defined(GOC_bcmp)
static inline __attribute__((always_inline)) int compare(const void *p, const void *q, size_t n) {
  const unsigned char *a = p, *b = q;
  for (; n >= 8; n -= 8, a += 8, b += 8) {
    unsigned long long x = *(const u64 *)a, y = *(const u64 *)b;
    if (x != y) {
      x = __builtin_bswap64(x), y = __builtin_bswap64(y);
      return x < y ? -1 : 1;
    }
  }
  for (; n; n--, a++, b++)
    if (*a != *b)
      return *a - *b;
  return 0;
}
#endif

#ifdef GOC_memcmp
int memcmp(const void *p, const void *q, size_t n) { return compare(p, q, n); }
#endif

#ifdef GOC_bcmp
int bcmp(const void *p, const void *q, size_t n) { return compare(p, q, n); }
#endif
