// malloc and free: a cache in front of musl's mallocng.
//
// mallocng has one lock for the whole process and gives memory back to the
// kernel eagerly, so that a loop of new and delete can spend half its time in
// it. A freed block goes to one of a fixed number of shards here, chosen by
// the goroutine, and the next malloc of its size class takes it from there.
// mallocng sees a block in a shard as still in use; its checks of the block's
// header are done before it enters, and a second free of it fails them.
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "meta.h"

#define SHARDS 32
#define CLASSES 48
#define MOST 64
#define SHARD_BYTES (4 << 20)

struct slot {
  struct meta *g;
  int idx;
};
struct shard {
  volatile int busy;
  int bytes;
  unsigned char n[CLASSES];
  struct slot slots[CLASSES][MOST];
} __attribute__((aligned(64)));
static struct shard shards[SHARDS];

// The goroutine's shard, or the next if someone is in it, or none.
static struct shard *enter(void) {
  uintptr_t g;
#ifdef __aarch64__
  __asm__("mov %0, x28" : "=r"(g));
#else
  __asm__("mov %%fs:-8, %0" : "=r"(g));
#endif
  unsigned i = (g >> 7) * 0x9E3779B97F4A7C15u >> 59;
  for (int k = 0; k < 2; ++k) {
    struct shard *s = &shards[(i + k) % SHARDS];
    if (!s->busy && !a_cas(&s->busy, 0, 1))
      return s;
  }
  return 0;
}
static void leave(struct shard *s) { __atomic_store_n(&s->busy, 0, __ATOMIC_RELEASE); }

// A block of 131052 bytes or more gets a mapping of its own and belongs to no
// size class, so it is not kept in the shards: it has a cache of its own.
// mallocng unmaps such a block at once, so a loop that grows a buffer by
// doubling takes a fresh zeroed mapping, and a minor fault per page, at every
// step -- V8's JSON writer spends more time in those faults than in the copy.
// What is kept here stays resident, so little of it is.
#define BIGS 8
#define BIG_BYTES (32 << 20)

struct big {
  struct meta *g;
  size_t usable;
};
static volatile int big_busy;
static int big_n;
static size_t big_bytes;
static struct big bigs[BIGS];

static void *cached_big(size_t n) {
  if (big_busy || a_cas(&big_busy, 0, 1))
    return 0;
  int best = -1;
  for (int i = 0; i < big_n; ++i)
    if (bigs[i].usable >= n && (best < 0 || bigs[i].usable < bigs[best].usable))
      best = i;
  // Half as much again is the most a request is served from, so that one big
  // mapping does not answer every smaller size and stay the size it is.
  if (best < 0 || bigs[best].usable - n > n / 2) {
    __atomic_store_n(&big_busy, 0, __ATOMIC_RELEASE);
    return 0;
  }
  struct meta *g = bigs[best].g;
  big_bytes -= (size_t)g->maplen * 4096;
  bigs[best] = bigs[--big_n];
  __atomic_store_n(&big_busy, 0, __ATOMIC_RELEASE);
  return enframe(g, 0, n, 0);
}

// Under the lock, so that the block is marked free before anyone can take it.
static int keep_big(struct meta *g, void *p) {
  size_t map = (size_t)g->maplen * 4096;
  if (big_busy || a_cas(&big_busy, 0, 1))
    return 0;
  if (big_n == BIGS || big_bytes + map > BIG_BYTES) {
    __atomic_store_n(&big_busy, 0, __ATOMIC_RELEASE);
    return 0;
  }
  ((unsigned char *)p)[-3] = 255;
  *(uint16_t *)((char *)p - 2) = 0;
  bigs[big_n++] = (struct big){g, get_stride(g) - IB};
  big_bytes += map;
  __atomic_store_n(&big_busy, 0, __ATOMIC_RELEASE);
  return 1;
}

static void *cached(size_t n) {
  if (n >= MMAP_THRESHOLD)
    return cached_big(n);
  int sc = size_to_class(n);
  struct shard *s = enter();
  if (!s)
    return 0;
  // mallocng serves an even class from the next one while there is little use
  // of it.
  if (!s->n[sc] && !(sc & 1))
    ++sc;
  int k = s->n[sc];
  // A block with a mapping of its own can be shorter than its class.
  if (!k || get_stride(s->slots[sc][k - 1].g) - IB < n) {
    leave(s);
    return 0;
  }
  struct slot b = s->slots[sc][k - 1];
  s->n[sc] = k - 1;
  s->bytes -= size_classes[sc] * UNIT;
  leave(s);
  return enframe(b.g, b.idx, n, 0);
}

#undef malloc
#undef free

void *__libc_malloc(size_t n) {
  void *p = cached(n);
  return p ? p : __libc_malloc_impl(n);
}

weak void *malloc(size_t n) { return __libc_malloc(n); }

void free(void *p) {
  if (!p)
    return;
  struct meta *g = get_meta(p);
  int sc = g->sizeclass;
  if (sc < CLASSES) {
    struct shard *s = enter();
    if (s) {
      int k = s->n[sc], size = size_classes[sc] * UNIT;
      if (k < MOST && s->bytes + size <= SHARD_BYTES) {
        int idx = get_slot_index(p);
        get_nominal_size(p, g->mem->storage + get_stride(g) * (idx + 1) - IB);
        // As in mallocng: the next free of p finds no header, and the next
        // use of the slot starts at another offset.
        ((unsigned char *)p)[-3] = 255;
        *(uint16_t *)((char *)p - 2) = 0;
        s->slots[sc][k] = (struct slot){g, idx};
        s->n[sc] = k + 1;
        s->bytes += size;
        leave(s);
        return;
      }
      leave(s);
    }
  } else if (sc == 63 && g->maplen) {
    get_nominal_size(p, g->mem->storage + get_stride(g) - IB);
    if (keep_big(g, p))
      return;
  }
  __libc_free(p);
}

static void *zeroed(size_t m, size_t n) {
  if (n && m > (size_t)-1 / n) {
    errno = ENOMEM;
    return 0;
  }
  n *= m;
  void *p = cached(n);
  if (!p) {
    p = __libc_malloc_impl(n);
    if (!p || is_allzero(p))
      return p;
  }
  return memset(p, 0, n);
}
void *__libc_calloc(size_t m, size_t n) { return zeroed(m, n); }
void *calloc(size_t m, size_t n) { return zeroed(m, n); }
