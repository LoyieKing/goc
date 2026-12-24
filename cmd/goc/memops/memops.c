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

#if defined(GOC_memcpy) || defined(GOC_memmove)
// From 33 to 127 bytes: two 32-byte groups at each end, the inner pair only
// where they do not already cover everything. No loop, and every load comes
// before every store, so an overlapping move upwards is safe too.
#define MID_MOVE(d, s, n)                                                      \
  do {                                                                         \
    v32 a = *(const v32 *)(s), b = *(const v32 *)((s) + (n) - 32);             \
    if ((n) > 64) {                                                            \
      v32 c = *(const v32 *)((s) + 32), e = *(const v32 *)((s) + (n) - 64);    \
      *(v32 *)((d) + 32) = c, *(v32 *)((d) + (n) - 64) = e;                    \
    }                                                                          \
    *(v32 *)(d) = a, *(v32 *)((d) + (n) - 32) = b;                             \
  } while (0)

// From 128 bytes up, where the destination is not inside the source: the
// first and the last group are read before the loop, which then starts at
// the destination's next 32-byte boundary (an unaligned store that crosses a
// cache line costs one more cycle, and there are four of them per group).
// The head and the tail, both unaligned, are written at the end, and from
// registers, because an overlapping move upwards has by then overwritten the
// bytes they come from.
#define BIG_MOVE(d, s, n)                                                      \
  do {                                                                         \
    v32 first = *(const v32 *)(s), last = *(const v32 *)((s) + (n) - 32);      \
    size_t i = (-(size_t)(d)) & 31;                                            \
    for (; i + 128 <= (n); i += 128) {                                         \
      v32 a = *(const v32 *)((s) + i), b = *(const v32 *)((s) + i + 32);       \
      v32 c = *(const v32 *)((s) + i + 64), e = *(const v32 *)((s) + i + 96);  \
      *(v32 *)((d) + i) = a, *(v32 *)((d) + i + 32) = b;                       \
      *(v32 *)((d) + i + 64) = c, *(v32 *)((d) + i + 96) = e;                  \
    }                                                                          \
    for (; i + 32 < (n); i += 32)                                              \
      *(v32 *)((d) + i) = *(const v32 *)((s) + i);                             \
    *(v32 *)(d) = first;                                                       \
    *(v32 *)((d) + (n) - 32) = last;                                           \
  } while (0)

static void big_move(unsigned char *d, const unsigned char *s, size_t n) {
  BIG_MOVE(d, s, n);
}

#ifdef __x86_64__
// A v32 is two SSE2 moves in the baseline x86-64 that goc compiles for, and
// one in AVX2 (2.0x the bytes per second on a Ryzen 9 7900X at 8 KiB, and
// past what glibc's own AVX2 memcpy does there). The CPU is asked once.
__attribute__((target("avx2"))) static void big_move_avx2(unsigned char *d, const unsigned char *s,
                                                          size_t n) {
  BIG_MOVE(d, s, n);
}

static signed char avx2_ok = -1; // -1 not asked yet

// AVX2, and an operating system that saves the upper halves of the vector
// registers (what Go's internal/cpu checks for).
static int ask_avx2(void) {
  unsigned a, b, c, d;
  __asm__("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1u), "c"(0u));
  if (!(c & (1u << 26)) || !(c & (1u << 27)) || !(c & (1u << 28)))
    return 0; // XSAVE, OSXSAVE, AVX
  __asm__("xgetbv" : "=a"(a), "=d"(d) : "c"(0u));
  if ((a & 6u) != 6u)
    return 0; // the SSE and AVX state
  __asm__("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(7u), "c"(0u));
  return (b & (1u << 5)) != 0;
}

static inline __attribute__((always_inline)) void big(unsigned char *d, const unsigned char *s,
                                                      size_t n) {
  signed char ok = avx2_ok;
  if (__builtin_expect(ok < 0, 0))
    avx2_ok = ok = (signed char)ask_avx2();
  if (ok)
    big_move_avx2(d, s, n);
  else
    big_move(d, s, n);
}
#else
static inline __attribute__((always_inline)) void big(unsigned char *d, const unsigned char *s,
                                                      size_t n) {
  big_move(d, s, n);
}
#endif
#endif

#ifdef GOC_memcpy
void *memcpy(void *restrict dst, const void *restrict src, size_t n) {
  unsigned char *d = dst;
  const unsigned char *s = src;
  if (n <= 32) {
    SMALL_MOVE(d, s, n);
    return dst;
  }
  if (n >= 128) {
    big(d, s, n);
    return dst;
  }
  MID_MOVE(d, s, n);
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
    if (n >= 128) {
      big(d, s, n);
      return dst;
    }
    MID_MOVE(d, s, n);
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
