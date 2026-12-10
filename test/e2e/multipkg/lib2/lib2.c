/* C that calls a C function and updates a C global defined in package lib. */
#include <stdint.h>

int64_t lib_add3(int64_t a);
extern int64_t lib_counter;

int64_t helper(void) { return 2000; }

int64_t lib2_add5(int64_t a) {
  lib_counter++;
  return lib_add3(a) + 2 + helper();
}
