/* x86-64 part of libc_shim.c, which includes it; not compiled on its own.
 * Block copy/fill (SSE2 and ERMS), sqrt, the libm call sequence, 128/64
 * division. The portable rest of the shim calls these by name. */

/* ---------- block copy/fill ----------
 * goc_copy_small (libc_shim.c) handles n <= 64 with overlapping 8/4/2/1-byte
 * accesses. 64 bytes through 4 KiB use an SSE2 movups loop (the goc path has
 * no AVX). Larger sizes use rep movsb/stosb (ERMS). The stack is only 8-byte
 * aligned, so nothing here may use movaps. */
/* The loop is asm so -O3 does not turn it back into a memcpy libcall. */
static void goc_copy_sse2(unsigned char *d, const unsigned char *s, size_t n) {
  size_t chunks = n >> 6;
  unsigned char *dst = d;
  const unsigned char *src = s;
  __asm__ volatile(
      "test %[chunks], %[chunks]\n\t"
      "jz L%=e\n\t"
      "L%=l:\n\t"
      "movups (%[src]), %%xmm0\n\t"
      "movups 16(%[src]), %%xmm1\n\t"
      "movups 32(%[src]), %%xmm2\n\t"
      "movups 48(%[src]), %%xmm3\n\t"
      "movups %%xmm0, (%[dst])\n\t"
      "movups %%xmm1, 16(%[dst])\n\t"
      "movups %%xmm2, 32(%[dst])\n\t"
      "movups %%xmm3, 48(%[dst])\n\t"
      "add $64, %[src]\n\t"
      "add $64, %[dst]\n\t"
      "dec %[chunks]\n\t"
      "jnz L%=l\n\t"
      "L%=e:\n\t"
      : [dst] "+r"(dst), [src] "+r"(src), [chunks] "+r"(chunks)
      :
      : "xmm0", "xmm1", "xmm2", "xmm3", "cc", "memory");
  if (n & 63)
    goc_copy_small(dst, src, n & 63);
}

void *goc_memcpy(void *d, const void *s, size_t n) {
  /* A C loop is recognized as a memcpy libcall at -O3 and recursively
   * enters this freestanding implementation. */
  void *result = d;
  if (n <= 64) {
    goc_copy_small((unsigned char *)d, (const unsigned char *)s, n);
    return result;
  }
  if (n <= 4096) {
    goc_copy_sse2((unsigned char *)d, (const unsigned char *)s, n);
    return result;
  }
  __asm__ volatile("rep movsb" : "+D"(d), "+S"(s), "+c"(n) : : "memory");
  return result;
}

void *goc_memmove(void *d, const void *s, size_t n) {
  void *result = d;
  if (n <= 64) {
    goc_copy_small((unsigned char *)d, (const unsigned char *)s, n);
    return result;
  }
  if ((uintptr_t)d > (uintptr_t)s && (uintptr_t)d - (uintptr_t)s < n) {
    unsigned char *end = (unsigned char *)d + n - 1;
    const unsigned char *from = (const unsigned char *)s + n - 1;
    __asm__ volatile("std; rep movsb; cld"
                     : "+D"(end), "+S"(from), "+c"(n) : : "cc", "memory");
  } else if (n <= 4096) {
    goc_copy_sse2((unsigned char *)d, (const unsigned char *)s, n);
  } else {
    __asm__ volatile("rep movsb" : "+D"(d), "+S"(s), "+c"(n) : : "memory");
  }
  return result;
}

/* always_inline: a real call to goc_memset from its own SSE2 tail is a
 * nosplit cycle (the body has no call, so goc-llc marks the small leaf
 * frame nosplit and the linker rejects the recursion). */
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
  void *result = d;
  unsigned char byte = (unsigned char)c;
  if (n <= 64) {
    goc_memset_small((unsigned char *)d, byte, n);
    return result;
  }
  if (n <= 4096) {
    size_t chunks = n >> 6;
    unsigned char *dst = (unsigned char *)d;
    uint64_t v = (uint64_t)byte * 0x0101010101010101ull;
    __asm__ volatile(
        "movq %[v], %%xmm0\n\t"
        "punpcklqdq %%xmm0, %%xmm0\n\t"
        "test %[chunks], %[chunks]\n\t"
        "jz L%=e\n\t"
        "L%=l:\n\t"
        "movups %%xmm0, (%[dst])\n\t"
        "movups %%xmm0, 16(%[dst])\n\t"
        "movups %%xmm0, 32(%[dst])\n\t"
        "movups %%xmm0, 48(%[dst])\n\t"
        "add $64, %[dst]\n\t"
        "dec %[chunks]\n\t"
        "jnz L%=l\n\t"
        "L%=e:\n\t"
        : [dst] "+r"(dst), [chunks] "+r"(chunks)
        : [v] "r"(v)
        : "xmm0", "cc", "memory");
    if (n & 63)
      goc_memset_small(dst, byte, n & 63);
    return result;
  }
  __asm__ volatile("rep stosb" : "+D"(d), "+c"(n) : "a"(byte) : "memory");
  return result;
}

/* ---------- sqrt ---------- */
double sqrt(double x) { double r; __asm__("sqrtsd %1, %0" : "=x"(r) : "x"(x)); return r; }

/* ---------- libm call sequence ----------
 * The trampoline (asm/goc_libm_amd64.S) realigns SP, then calls glibc, so
 * the SysV registers set up here are the ones glibc sees. The clobbers are
 * the SysV caller-saved registers. */
#define GOC_LIBC_CLOBBERS \
  "rax", "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11", \
  "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7", \
  "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15", \
  "cc", "memory"

#define GOC_LIBC1(name) \
  double name(double x) { \
    double out; \
    __asm__ volatile( \
        "movsd %1, %%xmm0\n\t" \
        "call goc_libc_" #name "\n\t" \
        "movsd %%xmm0, %0" \
        : "=m"(out) : "m"(x) : GOC_LIBC_CLOBBERS); \
    return out; \
  }

#define GOC_LIBC2(name) \
  double name(double x, double y) { \
    double out; \
    __asm__ volatile( \
        "movsd %1, %%xmm0\n\t" \
        "movsd %2, %%xmm1\n\t" \
        "call goc_libc_" #name "\n\t" \
        "movsd %%xmm0, %0" \
        : "=m"(out) : "m"(x), "m"(y) : GOC_LIBC_CLOBBERS); \
    return out; \
  }

/* ---------- 128/64 division (hi < d) ---------- */
static inline uint64_t goc_divq(uint64_t hi, uint64_t lo, uint64_t d) {
  uint64_t q, r;  /* requires hi < d */
  __asm__("divq %4" : "=a"(q), "=d"(r) : "a"(lo), "d"(hi), "r"(d) : "cc");
  (void)r;
  return q;
}
