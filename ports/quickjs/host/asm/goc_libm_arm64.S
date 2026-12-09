/* Trampolines from the goc shim to the system libm on arm64 (darwin
 * libSystem, or glibc libm on linux).
 *
 * The converter turns the shim's `bl goc_libc_sin` into a Go relocation to
 * main.goc_libc_sin. On arm64 the goroutine stack keeps SP 16-byte
 * aligned, so no realignment is needed: each trampoline is a tail branch,
 * and libm returns straight to the shim through the BL's LR. d0/d1 go in,
 * d0 comes out (libc_shim_libm.inc). The call runs on the goroutine stack;
 * libm does not switch stacks.
 *
 * ports/quickjs/build.sh assembles this into embed/ and cli/ as a .syso.
 */
#ifdef __APPLE__
#define GOC_SYM(name) _##name
#define GOC_LIBM(name) _##name
#else
#define GOC_SYM(name) name
#define GOC_LIBM(name) name
#endif

.text

.macro libm_jmp name
	.globl GOC_SYM(main.goc_libc_\name)
	.p2align 2
GOC_SYM(main.goc_libc_\name):
	b GOC_LIBM(\name)
.endm

libm_jmp pow
libm_jmp hypot
libm_jmp fmod
libm_jmp acos
libm_jmp acosh
libm_jmp asin
libm_jmp asinh
libm_jmp atan
libm_jmp atan2
libm_jmp atanh
libm_jmp cbrt
libm_jmp cos
libm_jmp cosh
libm_jmp exp
libm_jmp expm1
libm_jmp log
libm_jmp log10
libm_jmp log1p
libm_jmp log2
libm_jmp sin
libm_jmp sinh
libm_jmp tan
libm_jmp tanh
