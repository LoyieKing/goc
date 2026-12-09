/* Minimal stdlib.h for the goc QuickJS host. Allocation, abort and strtod
 * are the shim's (goc_-prefixed via -D); the other declarations only keep
 * the engine's #include lines compiling: goc-compiled C cannot call libc,
 * so a use of one fails at link time. */
#ifndef GOC_INC_STDLIB_H
#define GOC_INC_STDLIB_H
#include <stddef.h>
#include <alloca.h>
#define EXIT_SUCCESS 0
#define EXIT_FAILURE 1
#define RAND_MAX 2147483647
void *malloc(size_t n);
void *calloc(size_t n, size_t sz);
void *realloc(void *p, size_t n);
void free(void *p);
size_t malloc_usable_size(void *p);
void abort(void);
void exit(int status);
int atexit(void (*f)(void));
double atof(const char *s);
int atoi(const char *s);
long atol(const char *s);
long long atoll(const char *s);
long strtol(const char *s, char **end, int base);
long long strtoll(const char *s, char **end, int base);
unsigned long strtoul(const char *s, char **end, int base);
unsigned long long strtoull(const char *s, char **end, int base);
double strtod(const char *s, char **end);
float strtof(const char *s, char **end);
void qsort(void *base, size_t n, size_t sz, int (*cmp)(const void *, const void *));
void *bsearch(const void *key, const void *base, size_t n, size_t sz, int (*cmp)(const void *, const void *));
char *getenv(const char *name);
int abs(int x);
long labs(long x);
long long llabs(long long x);
int rand(void);
void srand(unsigned seed);
#endif
