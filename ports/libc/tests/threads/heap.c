/* malloc and stdio under many goroutines. */
#define _GNU_SOURCE
#include "check.h"
#include <errno.h>
#include <malloc.h>
#include <math.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum { SHELF = 64 };
static char *_Atomic shelf[SHELF]; /* blocks change hands here */

static unsigned next(unsigned *s) { *s ^= *s << 13; *s ^= *s >> 17; *s ^= *s << 5; return *s; }

/* The first 8 bytes say how long a block is, the others are its low byte. */
static void fill(char *p, size_t n)
{
	memcpy(p, &n, 8);
	memset(p + 8, (char)n, n - 8);
}
static int intact(const char *p)
{
	size_t n;
	memcpy(&n, p, 8);
	for (size_t i = 8; i < n; i++) if (p[i] != (char)n) return 0;
	return malloc_usable_size((void *)p) >= n;
}

int t_malloc(int id, int n)
{
	unsigned s = id*7919 + 1;
	for (int i = 0; i < 2000; i++) {
		size_t len = 8 + next(&s) % (i % 50 == 0 ? 300000 : i % 7 == 0 ? 5000 : 200);
		char *p = 0;
		switch (next(&s) % 5) {
		case 0: {
			size_t align = 16u << next(&s) % 9;
			CHECK(!posix_memalign((void **)&p, align, len) && (uintptr_t)p % align == 0);
			break;
		}
		case 1:
			CHECK(p = aligned_alloc(64, len));
			CHECK((uintptr_t)p % 64 == 0);
			break;
		case 2:
			CHECK(p = calloc(1, len));
			for (size_t k = 0; k < len; k++) CHECK(!p[k]);
			break;
		default:
			CHECK(p = malloc(len));
			CHECK((uintptr_t)p % 16 == 0);
		}
		fill(p, len);
		if (next(&s) % 4 == 0) {
			size_t more = 8 + next(&s) % 9000, had = len;
			CHECK(p = realloc(p, more));
			for (size_t k = 8; k < had && k < more; k++) CHECK(p[k] == (char)had);
			fill(p, more);
		}
		p = __atomic_exchange_n((char **)&shelf[next(&s) % SHELF], p, __ATOMIC_ACQ_REL);
		if (p) {
			CHECK(intact(p));
			free(p);
		}
	}
	return 0;
}
int t_malloc_end(int n)
{
	for (int i = 0; i < SHELF; i++) if (shelf[i]) { CHECK(intact(shelf[i])); free(shelf[i]); }
	/* volatile: clang takes malloc to succeed and to leave errno alone. */
	volatile int *e = &errno;
	*e = 0;
	void *volatile huge = malloc((size_t)1 << 62);
	CHECK(!huge && *e == ENOMEM);
	CHECK(posix_memalign((void **)&(void *){0}, 3, 8) == EINVAL);
	return 0;
}

static FILE *shared;
int t_stdio_begin(int n) { CHECK(shared = tmpfile()); return 0; }
int t_stdio(int id, int n)
{
	char b[200], w[50];
	int a, k;
	double d;
	for (int i = 0; i < 200; i++) {
		CHECK(fprintf(shared, "%d %d %.*s\n", id, i, id % 60 + 1, "============================================================") > 0);
		double v = (id + 1) / (i + 3.0);
		CHECK(snprintf(b, sizeof b, "%d|%.17g|%-10s|%Lg", i, v, "word", (long double)v) > 0);
		CHECK(sscanf(b, "%d|%lf|%49s%n", &a, &d, w, &k) == 3 && a == i && d == v && !strcmp(w, "word"));
		CHECK(strtod(strchr(b, '|') + 1, 0) == v);
	}
	char *text = 0;
	size_t len;
	FILE *m = open_memstream(&text, &len);
	CHECK(m);
	for (int i = 0; i < 100; i++) CHECK(fprintf(m, "%d,", i) > 0);
	CHECK(fclose(m) == 0 && len == 290 && !strncmp(text, "0,1,2,", 6));
	free(text);
	return 0;
}
int t_stdio_end(int n)
{
	int id, i, lines = 0;
	char bar[100], *l = 0;
	size_t cap = 0;
	rewind(shared);
	while (getline(&l, &cap, shared) > 0) {
		CHECK(sscanf(l, "%d %d %99s", &id, &i, bar) == 3);
		CHECK(strspn(bar, "=") == strlen(bar) && strlen(bar) == id % 60 + 1);
		lines++;
	}
	free(l);
	CHECK(lines == 200*n && fclose(shared) == 0);
	return 0;
}

/* Callbacks from the library into code whose frames move. */
struct rec { double key; int n; char pad[20]; };
static int up(const void *a, const void *b) { double x = *(double *)a, y = *(double *)b; return (x > y) - (x < y); }
static int by(const void *a, const void *b, void *arg)
{
	++*(int *)arg;
	return up(a, b);
}
int t_sort(int id, int n)
{
	struct rec r[300];
	unsigned s = id + 99;
	for (int round = 0; round < 10; round++) {
		int calls = 0;
		for (int i = 0; i < 300; i++) r[i] = (struct rec){ sin(next(&s) % 1000), i };
		if (round & 1) qsort(r, 300, sizeof *r, up);
		else qsort_r(r, 300, sizeof *r, by, &calls);
		CHECK(round & 1 || calls > 300);
		for (int i = 1; i < 300; i++) CHECK(r[i-1].key <= r[i].key);
		struct rec *f = bsearch(&r[123], r, 300, sizeof *r, up);
		CHECK(f && f->key == r[123].key);
	}
	struct tm tm;
	time_t t = 86400L*365*(id + 1), back;
	CHECK(gmtime_r(&t, &tm) && (back = timegm(&tm)) == t);
	return 0;
}
