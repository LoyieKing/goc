/* AArch64 part of libc_shim.c, which includes it; not compiled on its own.
 * Block copy/fill (NEON), sqrt, the libm call sequence, 128/64 division.
 * The portable rest of the shim calls these by name. */

/* ---------- block copy/fill ----------
 * goc_copy_small (libc_shim.c) handles n <= 64; larger sizes use unaligned
 * 16-byte LDP/STP of q registers, four per 64 bytes. */
/* The loops are asm so -O3 does not turn them back into memcpy/memset
 * libcalls. Unaligned 16-byte LDP/STP of q registers; four per 64 bytes. */
static void goc_copy_neon(unsigned char *d, const unsigned char *s, size_t n) {
  size_t chunks = n >> 6;
  unsigned char *dst = d;
  const unsigned char *src = s;
  if (chunks)
    __asm__ volatile(
        "1:\n\t"
        "ldp q0, q1, [%[src]]\n\t"
        "ldp q2, q3, [%[src], #32]\n\t"
        "add %[src], %[src], #64\n\t"
        "stp q0, q1, [%[dst]]\n\t"
        "stp q2, q3, [%[dst], #32]\n\t"
        "add %[dst], %[dst], #64\n\t"
        "subs %[chunks], %[chunks], #1\n\t"
        "b.ne 1b\n\t"
        : [dst] "+r"(dst), [src] "+r"(src), [chunks] "+r"(chunks)
        :
        : "v0", "v1", "v2", "v3", "cc", "memory");
  if (n & 63)
    goc_copy_small(dst, src, n & 63);
}

/* Overlapping copy with d above s: 64-byte blocks from the end down. Each
 * block is loaded completely before it is stored. */
static void goc_copy_neon_backward(unsigned char *d, const unsigned char *s,
                                   size_t n) {
  size_t chunks = n >> 6;
  unsigned char *dst = d + n;
  const unsigned char *src = s + n;
  if (chunks)
    __asm__ volatile(
        "1:\n\t"
        "ldp q0, q1, [%[src], #-64]\n\t"
        "ldp q2, q3, [%[src], #-32]\n\t"
        "sub %[src], %[src], #64\n\t"
        "stp q0, q1, [%[dst], #-64]\n\t"
        "stp q2, q3, [%[dst], #-32]\n\t"
        "sub %[dst], %[dst], #64\n\t"
        "subs %[chunks], %[chunks], #1\n\t"
        "b.ne 1b\n\t"
        : [dst] "+r"(dst), [src] "+r"(src), [chunks] "+r"(chunks)
        :
        : "v0", "v1", "v2", "v3", "cc", "memory");
  /* The n & 63 head is below the blocks; goc_copy_small loads before it
   * stores, so the overlap is safe. */
  if (n & 63)
    goc_copy_small(d, s, n & 63);
}

void *goc_memcpy(void *d, const void *s, size_t n) {
  if (n <= 64)
    goc_copy_small((unsigned char *)d, (const unsigned char *)s, n);
  else
    goc_copy_neon((unsigned char *)d, (const unsigned char *)s, n);
  return d;
}

void *goc_memmove(void *d, const void *s, size_t n) {
  if (n <= 64)
    goc_copy_small((unsigned char *)d, (const unsigned char *)s, n);
  else if ((uintptr_t)d > (uintptr_t)s && (uintptr_t)d - (uintptr_t)s < n)
    goc_copy_neon_backward((unsigned char *)d, (const unsigned char *)s, n);
  else
    goc_copy_neon((unsigned char *)d, (const unsigned char *)s, n);
  return d;
}

/* always_inline: a real call to goc_memset from its own tail is a nosplit
 * cycle (the body has no call, so goc-llc marks the small leaf frame
 * nosplit and the linker rejects the recursion). */
static inline __attribute__((always_inline)) void goc_memset_small(
    unsigned char *p, unsigned char byte, size_t n) {
  uint64_t v = (uint64_t)byte * 0x0101010101010101ull;
  if (n >= 16) {
    goc_st8(p, v); goc_st8(p + 8, v);
    goc_st8(p + n - 16, v); goc_st8(p + n - 8, v);
    if (n > 32) {
      goc_st8(p + 16, v); goc_st8(p + 24, v);
      goc_st8(p + n - 32, v); goc_st8(p + n - 24, v);
    }
  } else if (n >= 8) {
    goc_st8(p, v); goc_st8(p + n - 8, v);
  } else if (n >= 4) {
    goc_st4(p, (uint32_t)v); goc_st4(p + n - 4, (uint32_t)v);
  } else if (n) {
    p[0] = byte; p[n >> 1] = byte; p[n - 1] = byte;
  }
}

void *goc_memset(void *d, int c, size_t n) {
  unsigned char byte = (unsigned char)c;
  if (n <= 64) {
    goc_memset_small((unsigned char *)d, byte, n);
    return d;
  }
  size_t chunks = n >> 6;
  unsigned char *dst = (unsigned char *)d;
  uint64_t v = (uint64_t)byte * 0x0101010101010101ull;
  __asm__ volatile(
      "dup v0.2d, %[v]\n\t"
      "1:\n\t"
      "stp q0, q0, [%[dst]]\n\t"
      "stp q0, q0, [%[dst], #32]\n\t"
      "add %[dst], %[dst], #64\n\t"
      "subs %[chunks], %[chunks], #1\n\t"
      "b.ne 1b\n\t"
      : [dst] "+r"(dst), [chunks] "+r"(chunks)
      : [v] "r"(v)
      : "v0", "cc", "memory");
  if (n & 63)
    goc_memset_small(dst, byte, n & 63);
  return d;
}

/* ---------- sqrt ---------- */
double sqrt(double x) { double r; __asm__("fsqrt %d0, %d1" : "=w"(r) : "w"(x)); return r; }

/* ---------- libm call sequence ----------
 * SP is always 16-byte aligned on arm64, and the trampoline
 * (asm/goc_libm_arm64.S) is a tail branch to the libm entry: its LR is this
 * BL's, so x30 is clobbered. x28 (g) is callee-saved; x18 is a temporary on
 * linux and reserved on darwin. AAPCS64 preserves only the low halves of
 * v8-v15, so every vector register is a clobber. */
#ifdef GOC_QJS_DARWIN
#define GOC_LIBC_X18
#else
#define GOC_LIBC_X18 "x18",
#endif
#define GOC_LIBC_CLOBBERS \
  "x1", "x2", "x3", "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", \
  "x12", "x13", "x14", "x15", "x16", "x17", GOC_LIBC_X18 "x30", \
  "v1", "v2", "v3", "v4", "v5", "v6", "v7", "v8", "v9", "v10", "v11", \
  "v12", "v13", "v14", "v15", "v16", "v17", "v18", "v19", "v20", "v21", \
  "v22", "v23", "v24", "v25", "v26", "v27", "v28", "v29", "v30", "v31", \
  "cc", "memory"

#define GOC_LIBC1(name) \
  double name(double x) { \
    register double r0 __asm__("d0") = x; \
    register long x0 __asm__("x0"); \
    __asm__ volatile("bl goc_libc_" #name \
                     : "+w"(r0), "=r"(x0) : : GOC_LIBC_CLOBBERS); \
    return r0; \
  }

#define GOC_LIBC2(name) \
  double name(double x, double y) { \
    register double r0 __asm__("d0") = x; \
    register double r1 __asm__("d1") = y; \
    register long x0 __asm__("x0"); \
    __asm__ volatile("bl goc_libc_" #name \
                     : "+w"(r0), "+w"(r1), "=r"(x0) : : GOC_LIBC_CLOBBERS); \
    return r0; \
  }

/* ---------- 128/64 division (hi < d) ---------- */
/* (hi:lo) / d with hi < d, in 32-bit digits (Hacker's Delight divlu). */
static inline uint64_t goc_divq(uint64_t hi, uint64_t lo, uint64_t d) {
  int s = __builtin_clzll(d);
  d <<= s;
  hi = s ? (hi << s) | (lo >> (64 - s)) : hi;
  lo <<= s;
  uint64_t dh = d >> 32, dl = d & 0xffffffffu;
  uint64_t l1 = lo >> 32, l0 = lo & 0xffffffffu;
  uint64_t q1 = hi / dh, r = hi - q1 * dh;
  while (q1 >> 32 || q1 * dl > ((r << 32) | l1)) {
    q1--;
    r += dh;
    if (r >> 32)
      break;
  }
  uint64_t mid = (hi << 32) + l1 - q1 * d;
  uint64_t q0 = mid / dh;
  r = mid - q0 * dh;
  while (q0 >> 32 || q0 * dl > ((r << 32) | l0)) {
    q0--;
    r += dh;
    if (r >> 32)
      break;
  }
  return (q1 << 32) | q0;
}
