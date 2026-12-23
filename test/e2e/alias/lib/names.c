// Second names for data and for a variadic function, as musl's weak_alias
// makes them: each names the same bytes as the first name, in every object.
#include <stdarg.h>

int counter = 5;
extern int counter_alias __attribute__((weak, alias("counter")));
extern int counter_strong __attribute__((alias("counter")));

// The first name is static: the other files know only the second one.
static long hidden[4] = {10, 20, 30, 40};
extern long shown[4] __attribute__((alias("hidden")));

// A pointer in data to a second name, and a pointer variable with two names.
int *const to_alias = &counter_alias;
int *where = &counter;
extern int *where_alias __attribute__((weak, alias("where")));

// Overridden by other.c.
static int fallback = -1;
extern int replaced __attribute__((weak, alias("fallback")));

// Two weak names of one object; other.c defines one of them, used.c the
// other (musl's fflush.c and stdout.c, stderr.c).
static int *volatile none;
extern int *volatile used_a __attribute__((weak, alias("none")));
extern int *volatile used_b __attribute__((weak, alias("none")));
int used_get(void) { return (used_a ? *used_a : 0) * 100 + (used_b ? *used_b : 0); }

int sum(int n, ...) {
  va_list ap;
  int s = 0;
  va_start(ap, n);
  while (n--)
    s += va_arg(ap, int);
  va_end(ap);
  return s;
}
extern int sum_alias(int n, ...) __attribute__((weak, alias("sum")));

void hidden_add(int i, long by) { hidden[i] += by; }
long hidden_get(int i) { return hidden[i]; }
int fallback_get(void) { return fallback; }
int counter_get(void) { return counter; }

// What code generation calls for the % of doubles. The body and the function
// Go calls have different symbols.
double fmod(double x, double y) { return x - (double)(long)(x / y) * y; }
