/* The other side of a translation unit boundary: functions that hold a
 * pointer argument in memory for the time of the call. The struct they put it
 * in is on the shadow stack, where no stack copy rebases it, so the caller
 * must not hand them an address of the Go stack. */
#include "goc.h"
#include "keep.h"

typedef struct {
  char *buf;
  int64_t *out;
  int64_t n;
} sink;

int64_t sk_calls;
__attribute__((noinline)) static void put_char(sink *s, char c) {
  *(volatile int64_t *)&sk_calls = 1;
  s->buf[s->n++] = c;
}
__attribute__((noinline)) static void put_word(sink *s, int64_t v) {
  *(volatile int64_t *)&sk_calls = 1;
  s->out[s->n++] = v;
}
/* Read at run time: what they do with s is unknown to the compiler. */
void (*volatile sk_char)(sink *, char) = put_char;
void (*volatile sk_word)(sink *, int64_t) = put_word;

/* LLVM knows this name and marks buf and fmt nocapture in every caller. */
int vsnprintf(char *buf, size_t n, const char *fmt, va_list ap) {
  sink s = {.buf = buf};
  (void)ap;
  while (*fmt && (size_t)s.n + 1 < n)
    sk_char(&s, *fmt++);
  buf[s.n] = 0;
  return (int)s.n;
}

/* clang builds b in the caller's result buffer. */
big keep_mk(int64_t n) {
  big b;
  sink s = {.out = b.v};
  for (int i = 0; i < 8; i++)
    sk_word(&s, n + i);
  return b;
}

/* The caller's copy (arm64: a pointer to it) is a local whose address
 * escapes. */
int64_t keep_sum(big b, int64_t n) {
  sink s = {.out = b.v};
  int64_t sum = 0;
  for (int i = 0; i < 8; i++)
    sk_word(&s, b.v[i] + n);
  for (int i = 0; i < 8; i++)
    sum += b.v[i];
  return sum;
}
