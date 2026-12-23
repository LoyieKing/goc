// Uses the second names from another package.
extern int counter, counter_alias, *where_alias, replaced;
extern long shown[4];
int sum(int n, ...);
int sum_alias(int n, ...);

int same(const void *a, const void *b);

__attribute__((noinline)) void add(int *p, int n) {
  __asm__("" : "+r"(p) : : "memory");
  *p += n;
}

// An address within a function that has no symbol of its own there.
static void nothing(void) {}
__attribute__((noinline)) static unsigned long at(void) { return (unsigned long)nothing; }
__attribute__((noinline)) static unsigned long past(void) { return (unsigned long)nothing + 1; }

long main_check(void) {
  int before = counter;
  // A compiler may take two declared objects to be different ones, so one
  // function must not use both names.
  add(&counter_alias, 3);
  if (counter != before + 3 || *where_alias != before + 3 || !same(&counter, &counter_alias))
    return 1;
  if (shown[0] != 10 || shown[3] != 41 || replaced != 42)
    return 2;
  if (!same(sum_alias, sum) || sum_alias(2, 20, 22) != 42)
    return 3;
  // LLVM turns this into frem, and that into a call of fmod.
  volatile double x = 7.5, y = 2;
  if (__builtin_fmod(x, y) != 1.5)
    return 4;
  if (past() - at() != 1)
    return 5;
  return 0;
}
