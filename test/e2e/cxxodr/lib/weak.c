/* Weak definitions and references in C. */
#include <stdint.h>
#define WEAK __attribute__((weak))

WEAK long weak_hook(void) { return 1; }   /* package main has a strong one */
WEAK long weak_tunable = 10;              /* ... and here */
WEAK long weak_both(void) { return 7; }   /* weak there too */
WEAK long weak_here(void) { return 8; }   /* only here */

extern WEAK long weak_absent(void);       /* nowhere */
extern WEAK long weak_absent_var;
extern WEAK long weak_present(long);      /* strong in package main */

long lib_hook(void) { return weak_hook(); }
long lib_tunable(void) { return weak_tunable; }
void *lib_both(void) { return (void *)weak_both; }
long lib_here(void) { return weak_here(); }
long lib_absent(void) { return (weak_absent ? 1 : 0) + (&weak_absent_var ? 2 : 0); }
long lib_present(void) { return weak_present ? weak_present(4) : -1; }
long (*const lib_table[])(void) = {weak_hook, weak_absent, weak_both};
long lib_from_table(long i) { return lib_table[i] ? lib_table[i]() : -1; }
