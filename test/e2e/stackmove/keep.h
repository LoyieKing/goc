#ifndef KEEP_H
#define KEEP_H
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
typedef struct {
  int64_t v[8];
} big;
int vsnprintf(char *buf, size_t n, const char *fmt, va_list ap);
big keep_mk(int64_t n);
int64_t keep_sum(big b, int64_t n);
#endif
