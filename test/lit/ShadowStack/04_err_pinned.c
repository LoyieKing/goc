/* FAIL: locals that must stay on the goroutine stack (docs/design/
 * shadow-stack.md §4.4) and whose address escapes (§9), and the address of
 * a local returned through a pointer variable. */
#include "goc.h"
#include <stdarg.h>
#include <stdint.h>

extern void ext(void *);
extern char *extp(void);

struct gholder { gptr(int64_t) p; int64_t n; };

// The frame ends at the return, on the shadow stack too.
// CHECK: error: address of local 'x' ({{.*}}04_err_pinned.c:[[@LINE+2]]) is returned
int64_t *ret_via(int64_t n) {
  int64_t x = n;
  int64_t *p = &x;
  return p;
}

// The collector does not scan the shadow stack.
// Reported at the declaration, as clang does.
// CHECK: 04_err_pinned.c:[[@LINE+3]]:18: error: address of local 'h' ({{.*}}04_err_pinned.c:[[@LINE+3]]) escapes, but it holds Go pointers
// CHECK-NEXT: at: {{.*}}alloca
void go_pointer_field(gptr(int64_t) p) {
  struct gholder h;
  h.p = p;
  h.n = 1;
  ext(&h);
}

// A va_list given to a v-function stays on the goroutine stack: no error.
void keep_va(int n, ...) {
  va_list ap;
  va_start(ap, n);
  ext(&ap);
  va_end(ap);
}

// An integer computed from a local's address may be returned (QuickJS's
// u32toa returns buf1 + sizeof(buf1) - q): no error.
int64_t len_only(int64_t n) {
  char buf1[10], *q = buf1 + sizeof(buf1);
  do {
    *--q = (char)('0' + n % 10);
    n /= 10;
  } while (n);
  int64_t len = buf1 + sizeof(buf1) - q;
  ext(q);
  return len;
}

// Returned only by the look of it: the result is the other half of a struct
// that also holds an address in the array (std::format of an integer), or the
// address is ruled out before the return. No error.
struct inout { const char *in; char *out; };
static struct inout copy(const char *f, const char *l, char *o) {
  while (f != l)
    *o++ = *f++;
  return (struct inout){f, o};
}
char *other_half(char *o) {
  char a[4] = "abc";
  return copy(a, a + 3, o).out;
}
char *not_if_local(int64_t n) {
  char buf[8], *p = n < 8 ? buf : extp();
  p[n] = 0;
  ext(p);
  return p == buf ? 0 : p;
}
char *not_if_local_var(int64_t n) {
  char buf[8], *p = buf;
  if (n >= 8)
    p = extp();
  ext(p);
  if (p == buf)
    return 0;
  return p;
}

// Not escaping: no error.
// CHECK-NOT: error:
// CHECK: summary: 2 error(s)
int64_t local_only(gptr(int64_t) p) {
  struct gholder h;
  h.p = p;
  return *h.p;
}

// RUN: %goc-clang-ll -target x86_64-linux-gnu -g -o %t.ll %s
// RUN: not %goc-color-escape -default-ptr-color=cptr %t.ll -o %t.out.ll 2>&1 | FileCheck %s
