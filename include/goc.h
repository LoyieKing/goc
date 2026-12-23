/* goc.h — pointer colors for goc's patched Clang (docs/language.md)
 *
 * The colors are native attributes of the patched Clang (clang/patches,
 * clang/sema/SemaGocColors.cpp): __attribute__((goc_cptr|goc_sptr|goc_uptr|
 * goc_auto_ptr|goc_gptr)). Clang mirrors them into the IR, where the color
 * pass reads them.
 *
 * A stack pointer stored into non-stack cptr/auto T* is promoted to uptr by
 * the IR pass. Unsupported escapes and raw sptr returns stay hard errors.
 *
 * gptr(T) points into Go memory (a Go heap object, or a Go global). It comes
 * from Go: a parameter of a C function Go calls, a __go_extern result, or a
 * pointer read out of Go memory. The frame map keeps what C holds alive,
 * and every pointer store, memcpy, memmove or memset into Go memory takes
 * Go's write barrier (docs/language.md §3.5).
 */
#ifndef GOC_H
#define GOC_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GOC_ANN_CPTR __attribute__((goc_cptr))
#define GOC_ANN_SPTR __attribute__((goc_sptr))
#define GOC_ANN_UPTR __attribute__((goc_uptr))
#define GOC_ANN_AUTO __attribute__((goc_auto_ptr))
#define GOC_ANN_GPTR __attribute__((goc_gptr))

#define cptr(T) T *GOC_ANN_CPTR
#define sptr(T) T *GOC_ANN_SPTR
#define uptr(T) T *GOC_ANN_UPTR
#define auto_ptr(T) T *GOC_ANN_AUTO
#define gptr(T) T *GOC_ANN_GPTR
/* A Go func value (closure, method value or function), F a function type:
 * typedef int64_t binop(int64_t, int64_t); gofunc(binop) f; f(1, 2).
 * It is a gptr to Go's funcval; goc calls it through a stub that puts it in
 * Go's closure context register. Parameter and result types as for
 * __go_extern (docs/language.md §8.8). */
#define gofunc(F) gptr(F)

typedef void *GOC_ANN_CPTR goc_cptr;
typedef void *GOC_ANN_SPTR goc_sptr;
typedef void *GOC_ANN_UPTR goc_uptr;
typedef void *GOC_ANN_AUTO goc_auto_ptr;
typedef void *GOC_ANN_GPTR goc_gptr;

goc_uptr goc_uptr_from_sptr(goc_sptr p);
goc_uptr goc_uptr_from_cptr(goc_cptr p);
goc_sptr goc_uptr_as_sptr(goc_uptr u);
goc_cptr goc_uptr_as_cptr(goc_uptr u);
goc_uptr goc_uptr_from_sptr_hi(goc_sptr p, uintptr_t stack_hi);
goc_uptr goc_uptr_from_cptr_hi(goc_cptr p, uintptr_t stack_hi);
goc_sptr goc_uptr_as_sptr_hi(goc_uptr u, uintptr_t stack_hi);
goc_cptr goc_uptr_as_cptr_hi(goc_uptr u, uintptr_t stack_hi);

goc_cptr goc_alloc(size_t n);
void goc_free(goc_cptr p);

uintptr_t goc_stack_hi(void);
uintptr_t goc_stack_lo(void);
bool goc_stack_check(size_t need);

/* For a conservative garbage collector. Locals whose address escapes and, with
 * --fast-stack-alloca, alloca and VLAs are not on the goroutine stack but in
 * blocks of the calling goroutine's shadow stack. goc_shadow_block(0, &size)
 * is the newest block, goc_shadow_block(block, &size) the one before; 0 is the
 * end. The rest of the C frames lies between the stack pointer and
 * goc_stack_hi(), which changes when a call moves the stack. */
const void *goc_shadow_block(const void *after, size_t *size);

/* alloca(n) lowering (docs/language.md §7.2). Compiler-inserted. Result is cptr,
 * not a goroutine-stack sptr. scope is the function watermark. */
goc_cptr goc_dynalloc(size_t bytes, void **scope);
void goc_dynrelease(void **scope);
/* A VLA's scope: the mark to restore when the block ends (and each loop
 * iteration). Compiler-inserted for clang's stacksave / stackrestore. */
goc_cptr goc_dynsave(void **scope);

/* thread_local, _Thread_local and __thread variables belong to a goroutine.
 * Go does not say when one ends: their destructors run some time later, on
 * another goroutine. These two run them now, before they return.
 *
 * goc_tls_finish: those of the calling goroutine, which then finds all its
 * thread_locals at their initial values (at the same addresses).
 * goc_tls_reap: those of goroutines that have ended already. A destructor
 * that another goroutine has begun to run may not have returned yet. */
void goc_tls_finish(void);
void goc_tls_reap(void);
void goc_dynrestore(void **scope, goc_cptr mark);

#define __goc_nosplit __attribute__((annotate("goc.attr.nosplit")))
#define __goc_nowb __attribute__((annotate("goc.attr.nowb")))
#define __goc_safepoint __attribute__((annotate("goc.attr.safepoint")))

/* C-side import of a Go function. Applied to a declaration only.
 * goc emits a SysV-callable stub (spill area, g in R14, clear xmm15,
 * pcsp/stackmap) that calls go_sym.goabi. Ordinary C calls use the
 * declared name. The C name must differ from the Go symbol's base name
 * (e.g. goc_x_Foo calling main.Foo) so the stub and the Go function
 * do not collide. The Go callee is not required to be nosplit. */
#define __go_extern(go_sym) __attribute__((annotate("goc.attr.go_extern:" go_sym)))

/* Go's string, slice and interface headers, for __go_extern arguments and
 * results passed by value (Go `string`, `[]T`, `any` / an interface).
 * Arguments may point to C memory or this goroutine's stack; the Go callee
 * must not keep them after it returns. A result must not point into the Go
 * heap unless Go keeps that memory reachable (docs/language.md §8). */
typedef struct {
  const char *GOC_ANN_AUTO ptr;
  intptr_t len;
} goc_string;
typedef struct {
  void *GOC_ANN_AUTO ptr;
  intptr_t len;
  intptr_t cap;
} goc_slice;
typedef struct {
  void *GOC_ANN_AUTO type; /* the itab of a non-empty interface */
  void *GOC_ANN_AUTO data;
} goc_iface;

#ifdef __cplusplus
}
#endif
#endif /* GOC_H */
