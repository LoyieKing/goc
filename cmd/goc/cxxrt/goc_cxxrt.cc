// The part of a C++ runtime that compiled C++ calls on its own: allocation,
// guards of function-local statics, thread_local storage, and a few ABI
// entry points (docs/design/cxx.md). goc has no libc++abi, so goc go compiles
// this file into one package of a program that uses any of it.
//
// What a program may replace is weak: a strong definition anywhere in the
// program wins. goc go defines
//   GOC_G_GOID, GOC_G_STATUS  offsets of goid and atomicstatus in runtime.g
//   GOC_START_REAPER          the Go function that runs __goc_tls_reap on a new
//                             goroutine (hooks.go adds it to the package)
//   GOC_DARWIN                the target is darwin
//   GOC_USER_NEW              the program has its own operator new(size_t)
//   GOC_LIBC                  the program has a C library: operator new is its
//                             malloc
//   GOC_NEW_HANDLER           the program has std::get_new_handler
//
// Goroutines share all of this. A lock below is held for a few instructions
// and no user code runs under it; a goroutine that finds one taken yields
// (its holder may be preempted). Waiting for a guard parks the goroutine.
#include "goc.h"

typedef __SIZE_TYPE__ size_t;
typedef unsigned long long u64;
typedef unsigned int u32;
typedef __UINTPTR_TYPE__ uptr_t;

#define WEAK __attribute__((weak))

namespace std {
enum class align_val_t : size_t {};
struct nothrow_t {
  explicit nothrow_t() = default;
};
extern const nothrow_t nothrow;
#ifdef GOC_NEW_HANDLER
using new_handler = void (*)();
new_handler get_new_handler() noexcept;
#endif
WEAK extern const nothrow_t nothrow{};
} // namespace std

namespace {
struct GoString {
  const char *p;
  long n;
};
} // namespace

extern "C" {
__go_extern("runtime.throw") void __goc_rt_throw(GoString s);
__go_extern("runtime.goyield") void __goc_rt_yield(void);
__go_extern(GOC_START_REAPER) void __goc_rt_start_reaper(void);
__go_extern("internal/poll.runtime_Semacquire") void __goc_rt_semacquire(u32 *addr);
__go_extern("internal/poll.runtime_Semrelease") void __goc_rt_semrelease(u32 *addr);
}

namespace {

template <int N> [[noreturn]] void fatal(const char (&msg)[N]) {
  __goc_rt_throw(GoString{msg, N - 1});
  __builtin_unreachable();
}

struct Lock {
  u32 word;
  void lock() {
    for (int i = 0; __atomic_exchange_n(&word, 1, __ATOMIC_ACQUIRE); ++i)
      if (i >= 32)
        __goc_rt_yield();
  }
  void unlock() { __atomic_store_n(&word, 0, __ATOMIC_RELEASE); }
};

inline uptr_t currentG() {
  uptr_t g;
#if defined(__aarch64__)
  __asm__("mov %0, x28" : "=r"(g));
#else
  __asm__("mov %%fs:-8, %0" : "=r"(g));
#endif
  return g;
}
// Never reused, unlike the g.
inline u64 goidOf(uptr_t g) {
  return __atomic_load_n((u64 *)(g + GOC_G_GOID), __ATOMIC_RELAXED);
}
inline bool isDead(uptr_t g) {
  // _Gdead, with or without _Gscan.
  return (__atomic_load_n((u32 *)(g + GOC_G_STATUS), __ATOMIC_ACQUIRE) & ~0x1000u) == 6;
}

} // namespace

// --- memory ---------------------------------------------------------------
//
// What this file needs for itself. Not the program's malloc, if it has one:
// that may use a thread_local or a function-local static, which allocate here.

namespace {

long rawMmap(size_t n) {
  const long prot = 3; // PROT_READ | PROT_WRITE
#if defined(__aarch64__)
  register long x0 __asm__("x0") = 0;
  register long x1 __asm__("x1") = (long)n;
  register long x2 __asm__("x2") = prot;
  register long x4 __asm__("x4") = -1;
  register long x5 __asm__("x5") = 0;
#ifdef GOC_DARWIN
  register long x3 __asm__("x3") = 0x1002; // MAP_PRIVATE | MAP_ANON
  register long x16 __asm__("x16") = 197;
  __asm__ volatile("svc #0x80\n\tcsinv x0, x0, xzr, cc"
                   : "+r"(x0), "+r"(x1)
                   : "r"(x2), "r"(x3), "r"(x4), "r"(x5), "r"(x16)
                   : "x17", "memory", "cc");
#else
  register long x3 __asm__("x3") = 0x22; // MAP_PRIVATE | MAP_ANONYMOUS
  register long x8 __asm__("x8") = 222;
  __asm__ volatile("svc #0"
                   : "+r"(x0)
                   : "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5), "r"(x8)
                   : "memory", "cc");
#endif
  return x0;
#else
  long r = 9;
  register long r10 __asm__("r10") = 0x22;
  register long r8 __asm__("r8") = -1;
  register long r9 __asm__("r9") = 0;
  __asm__ volatile("  syscall"
                   : "+a"(r)
                   : "D"(0L), "S"(n), "d"(prot), "r"(r10), "r"(r8), "r"(r9)
                   : "rcx", "r11", "memory", "cc");
  return r;
#endif
}

void rawMunmap(void *p, size_t n) {
#if defined(__aarch64__)
  register long x0 __asm__("x0") = (long)p;
  register long x1 __asm__("x1") = (long)n;
#ifdef GOC_DARWIN
  register long x16 __asm__("x16") = 73;
  __asm__ volatile("svc #0x80" : "+r"(x0), "+r"(x1) : "r"(x16) : "x17", "memory", "cc");
#else
  register long x8 __asm__("x8") = 215;
  __asm__ volatile("svc #0" : "+r"(x0) : "r"(x1), "r"(x8) : "memory", "cc");
#endif
#else
  long r = 11;
  __asm__ volatile("  syscall" : "+a"(r) : "D"(p), "S"(n) : "rcx", "r11", "memory", "cc");
#endif
}

void *mapPages(size_t n) {
  long r = rawMmap(n);
  return (u64)r >= (u64)-4096L ? nullptr : (void *)r;
}

// A block is a 16-byte header (its class, or the mapped size of a large one)
// and the caller's bytes, 16-byte aligned. Classes are multiples of 16 up to
// 1 KiB, then four per power of two up to 256 KiB; freed blocks stay on the
// list of their class. Larger blocks are mapped and unmapped on their own.
struct Header {
  u64 cls, size;
};
struct FreeBlock {
  FreeBlock *next;
};
constexpr size_t SmallMax = 1024, ClassMax = 256 << 10, ChunkSize = 1 << 20;
constexpr size_t MappedMax = (size_t)1 << 47; // all a process can address
constexpr int Classes = 64 + 4 * 8 + 1;
struct Class {
  Lock lock;
  FreeBlock *free;
} classes[Classes];
struct Chunk {
  Lock lock;
  char *at, *end;
} chunk;

int classOf(size_t &n) { // rounds n up to the class's size
  if (n <= SmallMax) {
    n = (n + 15) & ~(size_t)15;
    return (int)(n / 16) - 1;
  }
  int top = 63 - __builtin_clzll(n - 1); // 2^top < n <= 2^(top+1)
  size_t step = (size_t)1 << (top - 2);
  size_t k = (n - 1 - ((size_t)1 << top)) / step; // 0..3
  n = ((size_t)1 << top) + (k + 1) * step;
  return 64 + 4 * (top - 10) + (int)k;
}

char *carve(size_t n) {
  chunk.lock.lock();
  if ((size_t)(chunk.end - chunk.at) < n) {
    char *p = (char *)mapPages(ChunkSize);
    if (!p) {
      chunk.lock.unlock();
      return nullptr;
    }
    chunk.at = p; // the tail of the old chunk, under 256 KiB, is lost
    chunk.end = p + ChunkSize;
  }
  char *p = chunk.at;
  chunk.at += n;
  chunk.lock.unlock();
  return p;
}

void *allocate(size_t want) {
  if (want > MappedMax)
    return nullptr;
  size_t n = want + sizeof(Header);
  Header *h;
  if (n > ClassMax) {
    n = (n + 0xffff) & ~(size_t)0xffff;
    if (!(h = (Header *)mapPages(n)))
      return nullptr;
    h->cls = ~0ull;
    h->size = n;
    return h + 1;
  }
  int c = classOf(n);
  classes[c].lock.lock();
  FreeBlock *f = classes[c].free;
  if (f)
    classes[c].free = f->next;
  classes[c].lock.unlock();
  if (f)
    return f;
  h = (Header *)carve(n);
  if (!h)
    return nullptr;
  h->cls = (u64)c;
  return h + 1;
}

void release(void *p) {
  Header *h = (Header *)p - 1;
  if (h->cls == ~0ull) {
    rawMunmap(h, h->size);
    return;
  }
  if (h->cls >= Classes)
    fatal("goc: operator delete of a pointer operator new did not return");
  Class &c = classes[h->cls];
  FreeBlock *f = (FreeBlock *)p;
  c.lock.lock();
  f->next = c.free;
  c.free = f;
  c.lock.unlock();
}

} // namespace

namespace {

void *mustAllocate(size_t n) {
  void *p = allocate(n ? n : 1);
  if (!p)
    fatal("goc: operator new: out of memory");
  return p;
}
template <class T> T *make() {
  T *p = (T *)mustAllocate(sizeof(T));
  *p = T{};
  return p;
}

} // namespace

// --- operator new and delete ------------------------------------------------
//
// With a C library in the program they are malloc and free, as everywhere
// else; without one, the allocator above.

#ifdef GOC_LIBC
extern "C" void *malloc(size_t);
extern "C" void free(void *);
extern "C" int posix_memalign(void **, size_t, size_t);
#endif

namespace {

inline void *tryNew(size_t n) {
#ifdef GOC_LIBC
  return malloc(n ? n : 1);
#else
  return allocate(n ? n : 1);
#endif
}
inline void freeNew(void *p) {
#ifdef GOC_LIBC
  free(p);
#else
  if (p)
    release(p);
#endif
}

// f(), called again as long as it fails and there is a new handler, which may
// have found memory.
template <class F> inline void *retry(F f) {
  void *p;
  while (!(p = f())) {
#ifdef GOC_NEW_HANDLER
    if (std::new_handler h = std::get_new_handler()) {
      h();
      continue;
    }
#endif
    break;
  }
  return p;
}
inline void *newNothrow(size_t n) {
#ifdef GOC_USER_NEW
  return ::operator new(n);
#else
  return retry([=] { return tryNew(n); });
#endif
}
inline void *newOrDie(void *p) {
  if (!p)
    fatal("goc: operator new: out of memory");
  return p;
}

// An over-aligned block sits inside a larger one, whose address is in the
// word before it. (A C library has its own.)
inline size_t paddedSize(size_t n, size_t align) {
  size_t total = n + align + sizeof(void *);
  return total < n ? ~(size_t)0 : total;
}
inline void *alignIn(void *raw, size_t align) {
  if (!raw)
    return nullptr;
  uptr_t p = ((uptr_t)raw + sizeof(void *) + align - 1) & ~(uptr_t)(align - 1);
  ((void **)p)[-1] = raw;
  return (void *)p;
}
#if defined(GOC_LIBC) && !defined(GOC_USER_NEW)
inline void *newAligned(size_t n, size_t align) {
  return retry([=] {
    void *p;
    return posix_memalign(&p, align < sizeof p ? sizeof p : align, n ? n : 1) ? nullptr : p;
  });
}
inline void freeAligned(void *p) { ::operator delete(p); }
#else
inline void *newAligned(size_t n, size_t align) { return alignIn(newNothrow(paddedSize(n, align)), align); }
inline void freeAligned(void *p) {
  if (p)
    ::operator delete(((void **)p)[-1]);
}
#endif

} // namespace

// As in the standard library, every form ends in operator new(size_t) or
// operator delete(void *): a program that replaces only those replaces all.
// Without exceptions, operator new that finds no memory ends the program;
// the nothrow forms return null.
WEAK void *operator new(size_t n) { return newOrDie(retry([=] { return tryNew(n); })); }
WEAK void *operator new[](size_t n) { return ::operator new(n); }
WEAK void *operator new(size_t n, const std::nothrow_t &) noexcept { return newNothrow(n); }
WEAK void *operator new[](size_t n, const std::nothrow_t &) noexcept { return newNothrow(n); }
WEAK void *operator new(size_t n, std::align_val_t a) {
  return newOrDie(newAligned(n, (size_t)a));
}
WEAK void *operator new[](size_t n, std::align_val_t a) { return ::operator new(n, a); }
WEAK void *operator new(size_t n, std::align_val_t a, const std::nothrow_t &) noexcept {
  return newAligned(n, (size_t)a);
}
WEAK void *operator new[](size_t n, std::align_val_t a, const std::nothrow_t &t) noexcept {
  return ::operator new(n, a, t);
}

WEAK void operator delete(void *p) noexcept { freeNew(p); }
WEAK void operator delete[](void *p) noexcept { ::operator delete(p); }
WEAK void operator delete(void *p, size_t) noexcept { ::operator delete(p); }
WEAK void operator delete[](void *p, size_t) noexcept { ::operator delete[](p); }
WEAK void operator delete(void *p, const std::nothrow_t &) noexcept { ::operator delete(p); }
WEAK void operator delete[](void *p, const std::nothrow_t &) noexcept { ::operator delete[](p); }
WEAK void operator delete(void *p, std::align_val_t) noexcept { freeAligned(p); }
WEAK void operator delete[](void *p, std::align_val_t a) noexcept { ::operator delete(p, a); }
WEAK void operator delete(void *p, size_t, std::align_val_t a) noexcept { ::operator delete(p, a); }
WEAK void operator delete[](void *p, size_t, std::align_val_t a) noexcept { ::operator delete[](p, a); }
WEAK void operator delete(void *p, std::align_val_t a, const std::nothrow_t &) noexcept {
  ::operator delete(p, a);
}
WEAK void operator delete[](void *p, std::align_val_t a, const std::nothrow_t &) noexcept {
  ::operator delete[](p, a);
}

extern "C" {

// --- odds and ends of the ABI ---------------------------------------------

WEAK void *__dso_handle = nullptr;

WEAK void __cxa_pure_virtual() { fatal("goc: pure virtual function called"); }
WEAK void __cxa_deleted_virtual() { fatal("goc: deleted virtual function called"); }

// A Go program ends when main returns or os.Exit is called, with goroutines
// still running. Destructors of globals and function-local statics would run
// under them, so they never run.
WEAK int __cxa_atexit(void (*)(void *), void *, void *) { return 0; }

} // extern "C"

// --- function-local statics -----------------------------------------------
//
// The first byte of a guard says that the static is initialised; compiled
// code tests it before it calls. A guard whose initialiser is running has a
// Running record in its bucket, with the goroutines that wait for it.

namespace {
struct Waiter {
  Waiter *next;
  u32 sem;
};
struct Running {
  Running *next;
  u64 *guard, goid;
  Waiter *waiters;
};
struct Bucket {
  Lock lock;
  Running *running;
} buckets[64];

Bucket &bucketOf(u64 *guard) {
  return buckets[((u32)((uptr_t)guard >> 3) * 0x9E3779B9u) >> 26];
}

void finish(u64 *guard, bool done) {
  Bucket &b = bucketOf(guard);
  b.lock.lock();
  if (done)
    __atomic_store_n((char *)guard, 1, __ATOMIC_RELEASE);
  Running **link = &b.running;
  while (*link && (*link)->guard != guard)
    link = &(*link)->next;
  Running *r = *link;
  if (r)
    *link = r->next;
  b.lock.unlock();
  if (!r)
    return;
  Waiter *w = r->waiters;
  release(r);
  while (w) {
    // The waiter frees its record once it runs.
    Waiter *next = w->next;
    __goc_rt_semrelease(&w->sem);
    w = next;
  }
}
} // namespace

extern "C" {

WEAK int __cxa_guard_acquire(u64 *guard) {
  Bucket &b = bucketOf(guard);
  u64 me = goidOf(currentG());
  for (;;) {
    Running *mine = make<Running>();
    Waiter *w = make<Waiter>();
    b.lock.lock();
    int ret = -1;
    if (__atomic_load_n((char *)guard, __ATOMIC_ACQUIRE)) {
      ret = 0;
    } else {
      Running *r = b.running;
      while (r && r->guard != guard)
        r = r->next;
      if (!r) {
        mine->guard = guard;
        mine->goid = me;
        mine->next = b.running;
        b.running = mine;
        ret = 1;
      } else if (r->goid == me) {
        ret = 2;
      } else {
        w->next = r->waiters;
        r->waiters = w;
      }
    }
    b.lock.unlock();
    if (ret == 2)
      fatal("goc: a function-local static is used by its own initialiser");
    if (ret != 1)
      release(mine);
    if (ret < 0)
      __goc_rt_semacquire(&w->sem);
    release(w);
    if (ret >= 0)
      return ret;
  }
}
WEAK void __cxa_guard_release(u64 *guard) { finish(guard, true); }
WEAK void __cxa_guard_abort(u64 *guard) { finish(guard, false); }

} // extern "C"

// --- thread_local ----------------------------------------------------------
//
// A goroutine finds its variables through a hash table keyed by its g. The
// runtime uses the g of a goroutine that exited again for a new one, but
// never a goroutine id, so an entry records both: when the ids differ, the
// block belongs to a goroutine that is gone, and the new one starts with none.
//
// The runtime does not say when a goroutine exits. The blocks of dead
// goroutines are found when their g comes back with another id, and by a sweep
// over all entries once per that many first uses. Their destructors then run
// on a goroutine of their own, with the dead one's variables as its
// thread_locals.
//
// Table entries are only ever added, so finding one takes no lock. An entry
// changes hands under tls.lock.

namespace {
struct Control { // made by the goc-cxx pass (CxxTLS.cpp)
  u64 size, align;
  const void *image;
  u64 index;
};
struct Destructor {
  Destructor *next;
  void (*fn)(void *);
  void *obj;
};
struct Slot {
  void *addr, *raw;
  Control *c;
};
struct Block {
  Slot *slots;
  u64 count;
  Destructor *dtors;
  Block *next; // in tls.dead
};
struct Entry {
  Entry *next; // in the hash chain
  Entry *all;
  uptr_t g;
  u64 goid; // 0: no goroutine
  Block *block;
};
constexpr int TableBits = 14;
struct {
  Entry *table[1 << TableBits];
  Lock lock;
  Entry *all;
  Block *dead;       // with destructors to run
  u64 entries, uses; // since the last sweep
  u64 indexes;
} tls;

Entry **chainOf(uptr_t g) {
  return &tls.table[((u32)(g >> 4) * 0x9E3779B9u) >> (32 - TableBits)];
}
Entry *findEntry(uptr_t g) {
  for (Entry *e = __atomic_load_n(chainOf(g), __ATOMIC_ACQUIRE); e; e = e->next)
    if (e->g == g)
      return e;
  return nullptr;
}

void freeBlock(Block *b) {
  for (u64 i = 0; i < b->count; ++i)
    if (b->slots[i].raw)
      release(b->slots[i].raw);
  if (b->slots)
    release(b->slots);
  release(b);
}

// Takes the block off an entry whose goroutine is gone: to the dead list, or
// to *garbage if nothing has to run. Under tls.lock.
void detach(Entry *e, Block **garbage) {
  Block *b = e->block;
  e->block = nullptr;
  e->goid = 0;
  if (!b)
    return;
  Block **list = b->dtors ? &tls.dead : garbage;
  b->next = *list;
  *list = b;
}

// Detaches the blocks of all goroutines that are gone. Under tls.lock.
void sweep(Block **garbage) {
  for (Entry *o = tls.all; o; o = o->all)
    if (o->goid && (goidOf(o->g) != o->goid || isDead(o->g)))
      detach(o, garbage);
}
void freeBlocks(Block *b) {
  while (b) {
    Block *next = b->next;
    freeBlock(b);
    b = next;
  }
}

// The entry of the calling goroutine, which has none yet, with block b.
Entry *claimEntry(uptr_t g, u64 goid, Block *b) {
  Entry *fresh = nullptr;
  Entry *e = findEntry(g); // only this goroutine adds one for g
  if (!e)
    fresh = make<Entry>();
  Block *garbage = nullptr;
  tls.lock.lock();
  if (fresh) {
    e = fresh;
    e->g = g;
    e->all = tls.all;
    tls.all = e;
    Entry **chain = chainOf(g);
    e->next = *chain;
    __atomic_store_n(chain, e, __ATOMIC_RELEASE);
    ++tls.entries;
  }
  detach(e, &garbage);
  __atomic_store_n(&e->goid, goid, __ATOMIC_RELAXED);
  e->block = b;
  if (++tls.uses > tls.entries + 16) {
    tls.uses = 0;
    sweep(&garbage);
  }
  bool reap = tls.dead != nullptr;
  tls.lock.unlock();
  freeBlocks(garbage);
  if (reap)
    __goc_rt_start_reaper();
  return e;
}

Entry *currentEntry() {
  uptr_t g = currentG();
  u64 goid = goidOf(g);
  Entry *e = findEntry(g);
  if (e && __atomic_load_n(&e->goid, __ATOMIC_RELAXED) == goid)
    return e;
  return claimEntry(g, goid, make<Block>());
}

void initialize(char *p, const Control *c) {
  const char *from = (const char *)c->image;
  for (u64 k = 0; k < c->size; ++k)
    p[k] = from ? from[k] : 0;
}

// Last registered first; one may register more.
void runDestructors(Block *b) {
  while (Destructor *d = b->dtors) {
    b->dtors = d->next;
    d->fn(d->obj);
    release(d);
  }
}

// Runs the destructors of dead goroutines on this one, each with the dead
// one's variables as its thread_locals.
void runDead() {
  Entry *e = nullptr;
  Block *own = nullptr;
  for (;;) {
    tls.lock.lock();
    Block *b = tls.dead;
    if (b)
      tls.dead = b->next;
    tls.lock.unlock();
    if (!b)
      break;
    if (!e) {
      e = currentEntry();
      own = e->block;
    }
    e->block = b;
    runDestructors(b);
    e->block = own;
    freeBlock(b);
  }
}

__attribute__((noinline)) void *makeVariable(Block *b, Control *c) {
  u64 i = __atomic_load_n(&c->index, __ATOMIC_ACQUIRE);
  if (!i) {
    tls.lock.lock();
    i = c->index;
    if (!i)
      __atomic_store_n(&c->index, i = ++tls.indexes, __ATOMIC_RELEASE);
    tls.lock.unlock();
  }
  if (i >= b->count) {
    u64 count = i + 8 + b->count / 2;
    Slot *s = (Slot *)mustAllocate(count * sizeof(Slot));
    for (u64 k = 0; k < count; ++k)
      s[k] = k < b->count ? b->slots[k] : Slot{};
    if (b->slots)
      release(b->slots);
    b->slots = s;
    b->count = count;
  }
  char *raw = (char *)mustAllocate(c->size + c->align);
  char *p = (char *)(((uptr_t)raw + c->align - 1) & ~(uptr_t)(c->align - 1));
  initialize(p, c);
  b->slots[i] = Slot{p, raw, c};
  return p;
}
} // namespace

extern "C" {

void *__goc_tls_get(Control *c) {
  Block *b = currentEntry()->block;
  u64 i = __atomic_load_n(&c->index, __ATOMIC_ACQUIRE);
  if (i && i < b->count && b->slots[i].addr)
    return b->slots[i].addr;
  return makeVariable(b, c);
}

WEAK int __cxa_thread_atexit(void (*fn)(void *), void *obj, void *) {
  Block *b = currentEntry()->block;
  Destructor *d = make<Destructor>();
  d->fn = fn;
  d->obj = obj;
  d->next = b->dtors;
  b->dtors = d;
  return 0;
}

// For a C library whose threads are goroutines: the end of the calling one.
void __goc_tls_exit(void) { runDestructors(currentEntry()->block); }

// The goroutine that runs the destructors of dead ones.
void __goc_tls_reap(void) {
  runDead();
  goc_tls_finish();
}

// goc.h: the calling goroutine's variables, as if it ended here. They keep
// their addresses, which compiled code may have in a register, and start
// again from their initial values. So does the flag (a thread_local too) that
// says whether a file's dynamic initialisers have run.
void goc_tls_finish(void) {
  uptr_t g = currentG();
  Entry *e = findEntry(g);
  if (!e || __atomic_load_n(&e->goid, __ATOMIC_RELAXED) != goidOf(g))
    return;
  Block *b = e->block;
  runDestructors(b);
  for (u64 i = 0; i < b->count; ++i)
    if (b->slots[i].addr)
      initialize((char *)b->slots[i].addr, b->slots[i].c);
}

// goc.h: the variables of goroutines that have ended.
void goc_tls_reap(void) {
  Block *garbage = nullptr;
  tls.lock.lock();
  sweep(&garbage);
  tls.lock.unlock();
  freeBlocks(garbage);
  runDead();
}
} // extern "C"
