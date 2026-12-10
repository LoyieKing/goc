/* C of a goc package in another module; also called from the C of the
 * main module (extmod.c). */
#include "goc.h"
#include <stdint.h>

__go_extern("goc.local/extdep/calc.goSquare") int64_t calc_square(int64_t x);

int64_t calc_mul3(int64_t a) { return 3 * a + calc_square(a); }
