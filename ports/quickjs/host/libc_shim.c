/* Freestanding libc surface for quickjs-ng on goroutine stacks.
 *
 * goc-compiled C must not enter libc for allocation, I/O, or TLS: libc may
 * switch stacks in ways Go's stack discipline cannot describe. This shim
 * provides QuickJS's C heaps (one per runtime, libc_shim_heap.inc),
 * memory/string/formatting, vDSO clocks, and timezone conversions. The few
 * syscalls go through goc_sys.h (raw on linux/amd64, Go elsewhere).
 * libm is the exception. sqrt/floor/ceil/trunc/round are inline, and the
 * transcendentals are a direct call into the system libm (host/asm) so the
 * result stays bit-identical to it, including Math.sin(1).
 *
 * Portable C lives here and in the .inc files; everything tied to one
 * instruction set is in host/arch/<isa>.inc, everything tied to one OS's
 * syscalls behind goc_sys.h.
 * Unsupported I/O deliberately traps instead of faking values.
 * Runtimes on different goroutines run in parallel. The mutex / cond / once
 * operations park the goroutine in Go (libc_shim_sync.inc).
 *
 * QJS's C-ABI calls bind to the .impl bodies. Go uses the separate
 * ABIInternal entry thunks. C calls Go through __go_extern stubs; no
 * handwritten goabi asm.
 */
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>
#include <sys/time.h>
#include "../../../third_party/quickjs-ng/dtoa.h"
#include "../../../include/goc.h"
#define GOC_SYS_TU shim
#include "goc_sys.h"

/* ---------- pthread mutex / cond / once ---------- */
#include "libc_shim_sync.inc"

/* ---------- memory: one heap per QuickJS runtime, one shared ---------- */
#include "libc_shim_heap.inc"

/* ---------- string / memory ops ---------- */
/* Small sizes (<= 64 bytes) use overlapping unaligned 8/4/2/1-byte accesses:
 * every load happens before any store, so the same helper serves memmove.
 * Fixed-size __builtin_memcpy lowers to a single load/store, never a call.
 * Larger blocks are ISA-specific (host/arch). */
static inline uint64_t goc_ld8(const unsigned char *p) { uint64_t v; __builtin_memcpy(&v, p, 8); return v; }
static inline void goc_st8(unsigned char *p, uint64_t v) { __builtin_memcpy(p, &v, 8); }
static inline uint32_t goc_ld4(const unsigned char *p) { uint32_t v; __builtin_memcpy(&v, p, 4); return v; }
static inline void goc_st4(unsigned char *p, uint32_t v) { __builtin_memcpy(p, &v, 4); }

static inline void goc_copy_small(unsigned char *d, const unsigned char *s, size_t n) {
  if (n >= 16) {
    if (n <= 32) {
      uint64_t a = goc_ld8(s), b = goc_ld8(s + 8);
      uint64_t c = goc_ld8(s + n - 16), e = goc_ld8(s + n - 8);
      goc_st8(d, a); goc_st8(d + 8, b);
      goc_st8(d + n - 16, c); goc_st8(d + n - 8, e);
    } else {
      uint64_t a0 = goc_ld8(s), a1 = goc_ld8(s + 8), a2 = goc_ld8(s + 16), a3 = goc_ld8(s + 24);
      uint64_t b0 = goc_ld8(s + n - 32), b1 = goc_ld8(s + n - 24);
      uint64_t b2 = goc_ld8(s + n - 16), b3 = goc_ld8(s + n - 8);
      goc_st8(d, a0); goc_st8(d + 8, a1); goc_st8(d + 16, a2); goc_st8(d + 24, a3);
      goc_st8(d + n - 32, b0); goc_st8(d + n - 24, b1);
      goc_st8(d + n - 16, b2); goc_st8(d + n - 8, b3);
    }
  } else if (n >= 8) {
    uint64_t a = goc_ld8(s), b = goc_ld8(s + n - 8);
    goc_st8(d, a); goc_st8(d + n - 8, b);
  } else if (n >= 4) {
    uint32_t a = goc_ld4(s), b = goc_ld4(s + n - 4);
    goc_st4(d, a); goc_st4(d + n - 4, b);
  } else if (n) {
    unsigned char a = s[0], b = s[n >> 1], c = s[n - 1];
    d[0] = a; d[n >> 1] = b; d[n - 1] = c;
  }
}

/* ---------- ISA-specific: block copy/fill, sqrt, libm calls, 128/64 division ---------- */
#if defined(__x86_64__)
#include "arch/x86_64.inc"
#elif defined(__aarch64__)
#include "arch/aarch64.inc"
#else
#error "goc QuickJS shim: no host/arch file for this ISA"
#endif

int goc_memcmp(const void *a, const void *b, size_t n) {
  const unsigned char *x = (const unsigned char *)a, *y = (const unsigned char *)b;
  size_t i = 0;
  for (; i + 8 <= n; i += 8) {
    uint64_t u = goc_ld8(x + i), v = goc_ld8(y + i);
    if (u != v) {
      /* First differing byte is the most significant after a bswap. */
      u = __builtin_bswap64(u);
      v = __builtin_bswap64(v);
      return u < v ? -1 : 1;
    }
  }
  for (; i < n; i++)
    if (x[i] != y[i])
      return x[i] < y[i] ? -1 : 1;
  return 0;
}

void *goc_memchr(const void *s, int c, size_t n) {
  const unsigned char *p = (const unsigned char *)s;
  for (size_t i = 0; i < n; i++)
    if (p[i] == (unsigned char)c)
      return (void *)(p + i);
  return 0;
}

size_t goc_strlen(const char *s) {
  size_t n = 0;
  while (s[n])
    n++;
  return n;
}

int goc_strcmp(const char *a, const char *b) {
  while (*a && *a == *b) {
    a++;
    b++;
  }
  return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

int goc_strncmp(const char *a, const char *b, size_t n) {
  for (size_t i = 0; i < n; i++) {
    if (a[i] != b[i])
      return (int)(unsigned char)a[i] - (int)(unsigned char)b[i];
    if (!a[i])
      return 0;
  }
  return 0;
}

char *goc_strcpy(char *d, const char *s) {
  char *r = d;
  while ((*d++ = *s++))
    ;
  return r;
}

char *goc_strncpy(char *d, const char *s, size_t n) {
  size_t i = 0;
  for (; i < n && s[i]; i++)
    d[i] = s[i];
  for (; i < n; i++)
    d[i] = 0;
  return d;
}

char *goc_strchr(const char *s, int c) {
  for (;; s++) {
    if (*s == (char)c)
      return (char *)s;
    if (!*s)
      return 0;
  }
}

char *goc_strrchr(const char *s, int c) {
  const char *last = 0;
  for (;; s++) {
    if (*s == (char)c)
      last = s;
    if (!*s)
      return (char *)last;
  }
}

char *goc_strstr(const char *h, const char *n) {
  if (!*n)
    return (char *)h;
  for (; *h; h++) {
    const char *a = h, *b = n;
    while (*a && *b && *a == *b) {
      a++;
      b++;
    }
    if (!*b)
      return (char *)h;
  }
  return 0;
}

/* The rest of this translation unit, split by topic: */
#include "libc_shim_stdio.inc"
#include "libc_shim_libm.inc"
