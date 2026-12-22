/* C functions for right (main.go) and wrong (bad/) Go declarations. */
#include <stdint.h>

typedef struct {
  float x;
  int32_t y;
} gd_pt;
typedef struct {
  int64_t a[5];
} gd_big;
typedef struct {
  char c[600];
} gd_huge;
typedef union {
  int64_t i;
  double d;
} gd_word;
typedef struct {
  gd_word u;
  int64_t tag;
} gd_value;

int gd_add(int a, int b) { return a + b; }
gd_pt gd_make(gd_pt p) {
  p.x += 1;
  p.y -= 1;
  return p;
}
gd_big gd_sum(gd_pt p, gd_big b) {
  b.a[0] += p.y;
  return b;
}
gd_value gd_tag(gd_value v) {
  v.tag++;
  return v;
}
void gd_store(int64_t *p, int64_t v) { *p = v; }
int64_t gd_many(int64_t a, int32_t b, double c, uint8_t d) { return a + b + (int64_t)c + d; }
int64_t gd_first(gd_huge h) { return h.c[0]; }
int gd_var(int n, ...) { return n; }
