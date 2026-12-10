/* goc_callback.h — function pointers across the Go/C boundary
 * (docs/language.md §8.7).
 *
 * Go calling a C function pointer:
 *
 *   GOC_FNPTR_CALLER(call_binop, int64_t, (int64_t a, int64_t b), (a, b))
 *
 * defines int64_t call_binop(uintptr_t fn, int64_t a, int64_t b), which
 * calls fn(a, b). Go declares it as func call_binop(fn uintptr, a, b int64)
 * int64 and passes a C function address it got from C as a uintptr.
 *
 * A C function pointer that calls a Go closure:
 *
 *   GOC_CALLBACKS(binop_cb, 256, "main.binopCall", int64_t,
 *                 (int64_t a, int64_t b), (a, b))
 *
 * defines 256 trampolines; trampoline i calls the Go function
 * main.binopCall(slot int64, a, b int64) int64 with slot = i, through a
 * __go_extern stub. uintptr_t binop_cb(int64_t slot) returns trampoline
 * slot's address (0 out of range), which C code uses as an ordinary
 * int64_t (*)(int64_t, int64_t). The Go side keeps the closures in a table
 * indexed by slot (test/e2e/callback/main.go has one).
 *
 * The count is 16, 256 or 4096. It is fixed when the C is compiled: a C
 * function pointer carries no context, so each live closure needs its own
 * code address, and goc does not generate code at run time. When a C API
 * passes user data to its callback (JS_NewCFunctionData's func_data, qsort_r,
 * pthread_create's arg), pass the slot through it instead and one function
 * serves every closure. docs/roadmap.md has the plan to lift the limit.
 *
 * params is the parenthesized parameter list with names, () for none; args
 * repeats the names. ret may be void.
 */
#ifndef GOC_CALLBACK_H
#define GOC_CALLBACK_H

#include "goc.h"

#define GOC_CB_UNPAREN(...) __VA_ARGS__
#define GOC_CB_PREPEND_(first, ...) (first __VA_OPT__(, ) __VA_ARGS__)
#define GOC_CB_PREPEND(first, list) GOC_CB_PREPEND_(first, GOC_CB_UNPAREN list)

#define GOC_FNPTR_CALLER(name, ret, params, args)                                    \
  ret name GOC_CB_PREPEND(uintptr_t goc_fn, params) { return ((ret(*) params)goc_fn) args; }

/* GOC_CB_REP_<n>(M, ...) expands M(i, ...) for i = 0x0 .. n-1 (hex). */
#define GOC_CB_D16(M, p, ...)                                                        \
  M(p##0, __VA_ARGS__) M(p##1, __VA_ARGS__) M(p##2, __VA_ARGS__) M(p##3, __VA_ARGS__) \
  M(p##4, __VA_ARGS__) M(p##5, __VA_ARGS__) M(p##6, __VA_ARGS__) M(p##7, __VA_ARGS__) \
  M(p##8, __VA_ARGS__) M(p##9, __VA_ARGS__) M(p##a, __VA_ARGS__) M(p##b, __VA_ARGS__) \
  M(p##c, __VA_ARGS__) M(p##d, __VA_ARGS__) M(p##e, __VA_ARGS__) M(p##f, __VA_ARGS__)
#define GOC_CB_D256(M, p, ...)                                                       \
  GOC_CB_D16(M, p##0, __VA_ARGS__) GOC_CB_D16(M, p##1, __VA_ARGS__)                  \
  GOC_CB_D16(M, p##2, __VA_ARGS__) GOC_CB_D16(M, p##3, __VA_ARGS__)                  \
  GOC_CB_D16(M, p##4, __VA_ARGS__) GOC_CB_D16(M, p##5, __VA_ARGS__)                  \
  GOC_CB_D16(M, p##6, __VA_ARGS__) GOC_CB_D16(M, p##7, __VA_ARGS__)                  \
  GOC_CB_D16(M, p##8, __VA_ARGS__) GOC_CB_D16(M, p##9, __VA_ARGS__)                  \
  GOC_CB_D16(M, p##a, __VA_ARGS__) GOC_CB_D16(M, p##b, __VA_ARGS__)                  \
  GOC_CB_D16(M, p##c, __VA_ARGS__) GOC_CB_D16(M, p##d, __VA_ARGS__)                  \
  GOC_CB_D16(M, p##e, __VA_ARGS__) GOC_CB_D16(M, p##f, __VA_ARGS__)
#define GOC_CB_D4096(M, p, ...)                                                      \
  GOC_CB_D256(M, p##0, __VA_ARGS__) GOC_CB_D256(M, p##1, __VA_ARGS__)                \
  GOC_CB_D256(M, p##2, __VA_ARGS__) GOC_CB_D256(M, p##3, __VA_ARGS__)                \
  GOC_CB_D256(M, p##4, __VA_ARGS__) GOC_CB_D256(M, p##5, __VA_ARGS__)                \
  GOC_CB_D256(M, p##6, __VA_ARGS__) GOC_CB_D256(M, p##7, __VA_ARGS__)                \
  GOC_CB_D256(M, p##8, __VA_ARGS__) GOC_CB_D256(M, p##9, __VA_ARGS__)                \
  GOC_CB_D256(M, p##a, __VA_ARGS__) GOC_CB_D256(M, p##b, __VA_ARGS__)                \
  GOC_CB_D256(M, p##c, __VA_ARGS__) GOC_CB_D256(M, p##d, __VA_ARGS__)                \
  GOC_CB_D256(M, p##e, __VA_ARGS__) GOC_CB_D256(M, p##f, __VA_ARGS__)
#define GOC_CB_REP_16(M, ...) GOC_CB_D16(M, 0x, __VA_ARGS__)
#define GOC_CB_REP_256(M, ...) GOC_CB_D256(M, 0x, __VA_ARGS__)
#define GOC_CB_REP_4096(M, ...) GOC_CB_D4096(M, 0x, __VA_ARGS__)

#define GOC_CB_TRAMP(i, name, ret, params, args)                                     \
  static ret name##_t##i params { return name##_go GOC_CB_PREPEND((int64_t)i, args); }
#define GOC_CB_ENTRY(i, name, ret, params, args) name##_t##i,

#define GOC_CALLBACKS(name, n, go_sym, ret, params, args)                            \
  __go_extern(go_sym) ret name##_go GOC_CB_PREPEND(int64_t goc_slot, params);        \
  GOC_CB_REP_##n(GOC_CB_TRAMP, name, ret, params, args)                              \
  static ret(*const name##_tab[n]) params = {                                       \
      GOC_CB_REP_##n(GOC_CB_ENTRY, name, ret, params, args)};                        \
  uintptr_t name(int64_t slot) {                                                     \
    return slot >= 0 && slot < (n) ? (uintptr_t)name##_tab[slot] : 0;               \
  }

#endif /* GOC_CALLBACK_H */
