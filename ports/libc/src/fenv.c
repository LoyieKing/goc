/* <fenv.h> for x86-64 (musl has it in assembly). The control and status words
 * belong to a thread, and a goroutine changes threads: exception flags are
 * reliable only while nothing lets other goroutines run, and a rounding mode
 * would be inherited by whoever runs next. So only FE_TONEAREST can be set. */
#include <fenv.h>
#include <features.h>

#if !defined(__x86_64__)
#error "fenv.c: port me"
#endif

static unsigned mxcsr(void) { unsigned v; __asm__ volatile("stmxcsr %0" : "=m"(v)); return v; }
static void set_mxcsr(unsigned v) { __asm__ volatile("ldmxcsr %0" : : "m"(v)); }
static unsigned x87_status(void) { unsigned short v; __asm__ volatile("fnstsw %0" : "=a"(v)); return v; }

int feclearexcept(int mask)
{
	mask &= FE_ALL_EXCEPT;
	unsigned x87 = x87_status(), sse = mxcsr();
	if (x87 & mask) {
		__asm__ volatile("fnclex");
		sse |= x87 & FE_ALL_EXCEPT; /* what the x87 had besides mask */
	}
	set_mxcsr(sse & ~mask);
	return 0;
}

int feraiseexcept(int mask)
{
	set_mxcsr(mxcsr() | (mask & FE_ALL_EXCEPT));
	return 0;
}

int fetestexcept(int mask) { return (x87_status() | mxcsr()) & mask & FE_ALL_EXCEPT; }

int fegetround(void) { return mxcsr() >> 3 & 0xc00; }
hidden int __fesetround(int r) { return r == FE_TONEAREST ? 0 : -1; }

int fegetenv(fenv_t *e)
{
	__asm__ volatile("fnstenv %0" : "=m"(*e));
	__asm__ volatile("fldenv %0" : : "m"(*e)); /* fnstenv masks everything */
	e->__mxcsr = mxcsr();
	return 0;
}

/* The flags of *e; not its rounding mode and masks. */
int fesetenv(const fenv_t *e)
{
	unsigned flags = 0;
	if (e != FE_DFL_ENV) flags = (e->__status_word | e->__mxcsr) & FE_ALL_EXCEPT;
	__asm__ volatile("fnclex");
	set_mxcsr((mxcsr() & ~FE_ALL_EXCEPT) | flags);
	return 0;
}
