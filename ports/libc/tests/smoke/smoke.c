#include <errno.h>
#include <locale.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>

extern char *program_invocation_short_name;

int smoke(void) {
  char b[200];
  printf("hello %d %s %.17g %Lf %a\n", 42, "world", 0.1, 1.5L, 3.14);
  snprintf(b, sizeof b, "%5.3f|%-8s|%08x|%zu", M_PI, "ab", 0xbeef, sizeof(long double));
  puts(b);
  printf("%g %g %g %g\n", strtod("1e-5", 0), sin(1), pow(2, 0.5), exp(1));
  printf("sinl %.18Lg expl %.18Lg\n", sinl(1), expl(1));
  char *p = malloc(100000);
  strcpy(p, "malloc works");
  p = realloc(p, 1000000);
  puts(p);
  free(p);
  errno = 0;
  if (close(-1) != -1 || errno != EBADF) return 1;
  printf("%s env HOME set: %d, name %s, pagesize %ld, cpus>0: %d\n", strerror(errno), getenv("HOME") != 0,
         program_invocation_short_name, sysconf(_SC_PAGESIZE), sysconf(_SC_NPROCESSORS_ONLN) > 0);
  struct timespec a, c;
  clock_gettime(CLOCK_MONOTONIC, &a);
  usleep(20000);
  clock_gettime(CLOCK_MONOTONIC, &c);
  long ms = (c.tv_sec - a.tv_sec) * 1000 + (c.tv_nsec - a.tv_nsec) / 1000000;
  printf("slept ok: %d\n", ms >= 19 && ms < 500);
  time_t t = 0;
  struct tm tm;
  strftime(b, sizeof b, "%Y-%m-%d %H:%M:%S %A", gmtime_r(&t, &tm));
  puts(b);
  printf("%s %zu %ls\n", setlocale(LC_ALL, "C.UTF-8"), mbstowcs(0, "h\xc3\xa9llo", 0), L"wide");
  FILE *f = tmpfile();
  fprintf(f, "%d %s\n", 7, "seven");
  rewind(f);
  int n;
  if (fscanf(f, "%d %199s", &n, b) != 2 || n != 7 || strcmp(b, "seven")) return 2;
  fclose(f);
  return 0;
}
