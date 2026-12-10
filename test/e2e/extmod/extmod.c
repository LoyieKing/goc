/* C of the main module calling C of a goc package in another module. */
#include <stdint.h>

int64_t calc_mul3(int64_t a);

int64_t extmod_twice_mul3(int64_t a) { return 2 * calc_mul3(a); }
