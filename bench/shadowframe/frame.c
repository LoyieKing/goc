/* One C function with and without a local on the shadow stack
 * (docs/design/shadow-stack.md §8). */
#include <stdint.h>

int64_t *volatile sf_sink;

__attribute__((noinline)) static int64_t plain(int64_t a) {
  __asm__ volatile("" ::: "memory");
  return a * 3 + 1;
}

__attribute__((noinline)) static int64_t shadow(int64_t a) {
  int64_t x = a;
  sf_sink = &x;
  __asm__ volatile("" ::: "memory");
  return x * 3 + 1;
}

int64_t sf_plain(int64_t n) {
  int64_t s = 0;
  for (int64_t i = 0; i < n; i++)
    s += plain(i);
  return s;
}

/* Each call finds the goroutine's shadow stack empty and leaves it empty. */
int64_t sf_outermost(int64_t n) {
  int64_t s = 0;
  for (int64_t i = 0; i < n; i++)
    s += shadow(i);
  return s;
}

/* The caller has a frame there already, as in most of a C program. */
int64_t sf_nested(int64_t n) {
  int64_t s = 0;
  sf_sink = &s;
  for (int64_t i = 0; i < n; i++)
    s += shadow(i);
  return s;
}
