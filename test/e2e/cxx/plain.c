/* C in the same package as C++. */
#include <stdint.h>

int64_t from_cxx(int64_t x);
static int64_t helper(int64_t x) { return x + 1; }

int64_t plain_c(int64_t x) { return helper(from_cxx(x)); }
