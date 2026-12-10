/* gptr: C reading and writing Go memory (docs/language.md §3.5, §8.5).
 *
 * Every Go object here is allocated by Go and reaches C as a gptr: a
 * parameter, a __go_extern result, or a pointer read out of Go memory. C
 * keeps some of them only in its own frames while Go collects (the frame
 * map roots them), and writes pointers into Go objects while the collector
 * marks (each write takes Go's write barrier). main.go runs it all with
 * GODEBUG=gccheckmark=1 and a goroutine that collects continuously. */
#include "goc.h"
#include <stdint.h>

struct node { /* main.node */
  gptr(struct node) next;
  int64_t val;
  gptr(int64_t) box;
};

struct pair { /* main.pair */
  gptr(struct node) a;
  int64_t tag;
  gptr(int64_t) c;
  gptr(struct node) b;
};

__go_extern("main.newNode") gptr(struct node) gp_new_node(int64_t v);
__go_extern("main.newBox") gptr(int64_t) gp_new_box(int64_t v);
__go_extern("main.newTracked") gptr(int64_t) gp_new_tracked(int64_t v);
__go_extern("main.collect") int64_t gp_collect(void);
__go_extern("main.churn") void gp_churn(void);
__go_extern("main.grow") int64_t gp_grow(int64_t depth);
__go_extern("main.globalNode") gptr(struct node) gp_global_node(void);

static uint64_t step(uint64_t *s) {
  *s ^= *s << 13;
  *s ^= *s >> 7;
  *s ^= *s << 17;
  return *s;
}

/* A list in Go memory, linked by C: every link is a pointer store. */
gptr(struct node) gp_build(int64_t n) {
  gptr(struct node) head = 0;
  for (int64_t i = 0; i < n; i++) {
    gptr(struct node) nd = gp_new_node(i);
    nd->box = gp_new_box(i);
    nd->next = head;
    head = nd;
    if (i % 64 == 0)
      gp_churn();
  }
  return head;
}

/* Swap boxes between neighbours. Each swap deletes a pointer from one Go
 * object and inserts it into another: without the barrier the collector
 * loses boxes (gccheckmark reports them). */
int64_t gp_shuffle(gptr(struct node) head, int64_t rounds, uint64_t seed) {
  int64_t swaps = 0;
  for (int64_t r = 0; r < rounds; r++) {
    for (gptr(struct node) p = head; p && p->next; p = p->next) {
      if (step(&seed) & 1) {
        gptr(int64_t) t = p->box;
        p->box = p->next->box;
        p->next->box = t;
        swaps++;
      }
    }
    gp_churn();
  }
  return swaps;
}

/* Loop-carried Go pointers across calls that collect. */
int64_t gp_sum(gptr(struct node) head) {
  int64_t s = 0, k = 0;
  for (gptr(struct node) p = head; p; p = p->next) {
    gptr(int64_t) b = p->box;
    if (++k % 16 == 0)
      gp_churn();
    s += *b;
  }
  return s;
}

/* Objects only C holds: a parameter (Go's caller does not KeepAlive it), a
 * local, a field of a local struct. The stack also moves in between. */
struct holder {
  int64_t k;
  gptr(int64_t) p;
};

int64_t gp_keep(gptr(int64_t) param) {
  gptr(int64_t) local = gp_new_tracked(20);
  struct holder h;
  h.k = 1;
  h.p = gp_new_tracked(30);
  int64_t freed = gp_collect();
  int64_t g = gp_grow(200);
  freed += gp_collect();
  if (g != 201)
    return -1;
  return freed * 1000 + *param + *local + *h.p * h.k;
}

/* Bytes into pointer-free Go memory ([]byte): a copy at every alignment,
 * then a fill, then an overlapping move inside the Go buffer. */
void gp_fill(gptr(uint8_t) buf, int64_t n, uint8_t seed) {
  uint8_t tmp[320];
  for (int64_t off = 0; off < 8 && off < n; off++) {
    int64_t len = n - off < 320 ? n - off : 320;
    for (int64_t i = 0; i < len; i++)
      tmp[i] = (uint8_t)(seed + off + i);
    __builtin_memcpy(buf + off, tmp, (uint64_t)len);
  }
  if (n > 8)
    __builtin_memset(buf + n / 2, 0xab, (uint64_t)(n - n / 2 - 3));
}

void gp_shift(gptr(uint8_t) buf, int64_t n, int64_t by) {
  __builtin_memmove(buf + by, buf, (uint64_t)(n - by));
}

/* Whole structs holding pointers, swapped between two Go arrays through a
 * C stack temporary: a copy out of Go memory (the temporary's pointer
 * fields are frame-map roots), and copies into Go memory that take both
 * halves of the barrier. */
void gp_swap_pairs(gptr(struct pair) xs, gptr(struct pair) ys, int64_t n,
                   int64_t rounds, uint64_t seed) {
  for (int64_t r = 0; r < rounds; r++) {
    for (int64_t i = 0; i < n; i++) {
      if (step(&seed) & 1) {
        struct pair t = xs[i];
        xs[i] = ys[i];
        if (step(&seed) & 3)
          gp_churn();
        ys[i] = t;
      }
    }
    gp_churn();
  }
}

/* A fill of a struct holding pointers: the deletion barrier. */
void gp_clear(gptr(struct pair) p) {
  __builtin_memset(p, 0, sizeof *p);
  p->tag = -1;
}

/* A Go global (data/bss), written through the barrier. */
int64_t gp_global(int64_t v) {
  gptr(struct node) g = gp_global_node();
  g->box = gp_new_box(v);
  g->next = g;
  gp_collect();
  return *g->next->box;
}

/* An interior pointer: elements of a Go []*int64, from &s[k] on. */
void gp_fill_ptrs(gptr(gptr(int64_t)) elems, int64_t n) {
  for (int64_t i = 0; i < n; i++) {
    elems[i] = gp_new_box(i * 3);
    if (i % 8 == 0)
      gp_churn();
  }
}

/* A gptr result back to Go, from a function with several returns. */
gptr(struct node) gp_find(gptr(struct node) head, int64_t v) {
  for (gptr(struct node) p = head; p; p = p->next) {
    if (p->val == v)
      return p;
    if (p->val % 128 == 0)
      gp_churn();
  }
  return 0;
}

/* gptr and sptr in one frame while Go grows the stack under it. */
static int64_t through(gptr(struct node) n) { return n->val; }

__attribute__((noinline)) static int64_t through_noinline(gptr(struct node) n) {
  gp_churn();
  return n->next->val;
}

int64_t gp_deep(gptr(struct node) head) {
  int64_t local = 5;
  sptr(int64_t) sp = &local;
  gptr(struct node) second = head->next;
  int64_t g = gp_grow(300);
  return *sp + through(second) + through_noinline(head) + g + head->val;
}

/* A local without a color annotation: the TU default (cptr under goc go)
 * becomes gptr when a Go pointer is assigned to it. */
int64_t gp_plain_local(gptr(struct node) head) {
  struct node *q = head->next;
  gp_collect();
  return q->val + q->next->val;
}
