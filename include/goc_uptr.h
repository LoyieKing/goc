/* goc_uptr.h — uptr encode/decode (docs/language.md §3.3)
 *
 * Protocol (amd64 and arm64 user VA):
 *   MSB=0: absolute cptr address; use as pointer.
 *   MSB=1: offset from the owner g's stack.hi, as an int32 in bits 0-31;
 *          abs = stack_hi + (int64_t)(int32_t)stored. Bit 62 clear: bits
 *          32-61 tag the owning goroutine (the current-g API); bit 62 set:
 *          untagged (the explicit-hi API).
 * Wrong tag, or a tagged word decoded on another goroutine → FATAL
 * (docs/design/runtime.md §4.1).
 * No dsptr. No silent sptr→uptr promote (frontend still errors).
 *
 * There is no runtime library: goc-uptr-inline (SMUptrInline.cpp) gives
 * every function declared here an inline body, at every -O. The current-g
 * API reads the live g (amd64 %fs:-8, arm64 x28): stack.lo at g+0,
 * stack.hi at g+8. A wrong tag writes "goc FATAL uptr: ..." and traps.
 * Protocol and helpers: docs/design/runtime.md §4.
 */
#ifndef GOC_UPTR_H
#define GOC_UPTR_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef GOC_UPTR_MSB
#define GOC_UPTR_MSB ((uintptr_t)1 << 63)
#endif

#ifndef GOC_H
typedef void *goc_cptr;
typedef void *goc_sptr;
typedef void *goc_uptr;
typedef void *goc_auto_ptr;
#endif

static inline bool goc_uptr_is_stack_encoded(goc_uptr u) {
  return ((uintptr_t)u & GOC_UPTR_MSB) != 0;
}
static inline bool goc_uptr_is_cptr_encoded(goc_uptr u) {
  return ((uintptr_t)u & GOC_UPTR_MSB) == 0;
}

/* The sptr half is obsolete under the shadow stack (goc's default): a C
 * local whose address escapes lives off the goroutine stack and its plain
 * address stays valid (docs/design/shadow-stack.md §9). Define
 * GOC_UPTR_NO_DEPRECATE to silence the warning (--no-shadow-stack). */
#if defined(GOC_UPTR_NO_DEPRECATE) || !defined(__clang__)
#define GOC_SPTR_API_DEPRECATED
#else
#define GOC_SPTR_API_DEPRECATED                                               \
  __attribute__((deprecated("not needed under the shadow stack: use a plain " \
                            "pointer (docs/design/shadow-stack.md §9)")))
#endif

/* ---- Explicit-hi API ---- */
goc_uptr goc_uptr_from_cptr_hi(goc_cptr p, uintptr_t stack_hi);
GOC_SPTR_API_DEPRECATED goc_uptr goc_uptr_from_sptr_hi(goc_sptr p, uintptr_t stack_hi);
goc_cptr goc_uptr_as_cptr_hi(goc_uptr u, uintptr_t stack_hi);
GOC_SPTR_API_DEPRECATED goc_sptr goc_uptr_as_sptr_hi(goc_uptr u, uintptr_t stack_hi);

/* ---- Current-g API (stack.hi of the running goroutine) ---- */
goc_uptr goc_uptr_from_cptr(goc_cptr p);
GOC_SPTR_API_DEPRECATED goc_uptr goc_uptr_from_sptr(goc_sptr p);
goc_cptr goc_uptr_as_cptr(goc_uptr u);
GOC_SPTR_API_DEPRECATED goc_sptr goc_uptr_as_sptr(goc_uptr u);
/* Compiler-inserted, tag-aware conversions for source-level T* storage. */
goc_uptr goc_uptr_from_ptr(void *p);
void *goc_uptr_decode(goc_uptr u);
void *goc_uptr_require_cptr(void *p);

/* The running goroutine's g.stack.hi / g.stack.lo. */
uintptr_t goc_stack_hi(void);
uintptr_t goc_stack_lo(void);

/* Lowered C alloca(size): allocations stay live until the containing function
 * returns, then goc_dynrelease releases the invocation's entire scope.
 * --fast-stack-alloca: a bump pool per goroutine, in segments up to
 * --shadow-stack-max (docs/design/runtime.md §5), any number of goroutines
 * in such C code at once.
 * Otherwise malloc/free per alloca, chained per goroutine. */
void *goc_dynalloc(size_t bytes, void **scope);
void goc_dynrelease(void **scope);
/* A VLA's scope (clang's stacksave / stackrestore): restore drops what was
 * allocated since the mark. */
void *goc_dynsave(void **scope);
void goc_dynrestore(void **scope, void *mark);

#ifdef __cplusplus
}
#endif

#endif /* GOC_UPTR_H */
