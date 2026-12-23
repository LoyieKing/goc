// Uses the second names from another file of the package.
extern int counter, counter_alias, counter_strong, *where, *where_alias, *const to_alias;
extern long shown[4];
int sum_alias(int n, ...);
void hidden_add(int i, long by);
long hidden_get(int i);
int fallback_get(void);
int counter_get(void);

int replaced = 42;
static int seven = 7;
int *volatile used_a = &seven;
int used_get(void);
extern int zeros[3];

// Compilers may take the addresses of two declared objects to differ.
__attribute__((noinline)) int same(const void *a, const void *b) {
  __asm__("" : "+r"(a), "+r"(b));
  return a == b;
}

// After this the compiler has to read every variable again.
#define FORGET() __asm__ volatile("" : : : "memory")

long lib_check(void) {
  counter_alias = 6;
  FORGET();
  if (counter != 6 || counter_strong != 6 || counter_get() != 6)
    return 1;
  counter_strong++;
  FORGET();
  if (counter_alias != 7 || *to_alias != 7 || *where_alias != 7)
    return 2;
  if (!same(&counter, &counter_alias) || !same(&counter, &counter_strong) || !same(to_alias, &counter) || !same(&where, &where_alias))
    return 3;
  hidden_add(2, 5);
  if (shown[2] != 35)
    return 4;
  shown[3] = 41;
  if (hidden_get(3) != 41)
    return 5;
  if (replaced != 42 || fallback_get() != -1)
    return 6;
  if (sum_alias(3, 1, 2, 3) != 6)
    return 7;
  if (zeros[0] | zeros[1] | zeros[2])
    return 8;
  if (used_get() != 703)
    return 9;
  return 0;
}
