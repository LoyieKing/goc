/* Minimal time.h for the goc QuickJS host. struct tm keeps the glibc layout
 * the Go localtime bridge writes (asserted in libc_shim_stdio.inc). */
#ifndef GOC_INC_TIME_H
#define GOC_INC_TIME_H
#include <stddef.h>
typedef long time_t;
typedef long clock_t;
#define CLOCKS_PER_SEC 1000000L
struct timespec {
  time_t tv_sec;
  long tv_nsec;
};
typedef int clockid_t;
#define CLOCK_REALTIME 0
#define CLOCK_MONOTONIC 1
#define CLOCK_PROCESS_CPUTIME_ID 2
int clock_gettime(clockid_t clk, struct timespec *ts);
struct tm {
  int tm_sec, tm_min, tm_hour, tm_mday, tm_mon, tm_year;
  int tm_wday, tm_yday, tm_isdst;
  long tm_gmtoff;
  const char *tm_zone;
};
time_t time(time_t *t);
clock_t clock(void);
double difftime(time_t a, time_t b);
time_t mktime(struct tm *tm);
size_t strftime(char *s, size_t n, const char *fmt, const struct tm *tm);
char *asctime(const struct tm *tm);
char *ctime(const time_t *t);
struct tm *localtime_r(const time_t *t, struct tm *tm);
struct tm *gmtime_r(const time_t *t, struct tm *tm);
#endif
