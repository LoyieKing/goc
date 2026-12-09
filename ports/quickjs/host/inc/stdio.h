/* Minimal stdio.h for the goc QuickJS host. The formatting functions are
 * the shim's (goc_-prefixed via -D), FILE matches libc_shim_stdio.inc. */
#ifndef GOC_INC_STDIO_H
#define GOC_INC_STDIO_H
#include <stddef.h>
#include <stdarg.h>
#define EOF (-1)
typedef struct FILE FILE;
struct FILE { int fd; };
extern FILE *stdout;
extern FILE *stderr;
extern FILE *stdin;
int printf(const char *fmt, ...);
int fprintf(FILE *f, const char *fmt, ...);
int vfprintf(FILE *f, const char *fmt, va_list ap);
int vsnprintf(char *buf, size_t n, const char *fmt, va_list ap);
int snprintf(char *buf, size_t n, const char *fmt, ...);
int puts(const char *s);
int fputs(const char *s, FILE *f);
int fflush(FILE *f);
size_t fwrite(const void *p, size_t sz, size_t n, FILE *f);
int fputc(int c, FILE *f);
int putc(int c, FILE *f);
int putchar(int c);
#endif
