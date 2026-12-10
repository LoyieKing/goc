/* C in a package other than main: called from Go in this package, calls
 * back into it through __go_extern, and is used by lib2's C. */
#include "goc.h"
#include <stdint.h>

__go_extern("goc.local/e2e/multipkg/lib.goTwice")
int64_t lib_go_twice(int64_t x);

int64_t lib_counter; /* lib2's C increments it */

/* lib2 defines a helper of the same name; each package uses its own. */
int64_t helper(void) { return 1000; }

int64_t lib_add3(int64_t a) { return lib_go_twice(a) + 3; }

int64_t lib_count(void) { return lib_counter + helper(); }
