#include "new.h"

#define CHECK(c) do { if (!(c)) return __LINE__; } while (0)
typedef __UINTPTR_TYPE__ uptr;

static bool aligned(void *p, uptr a) { return p && ((uptr)p & (a - 1)) == 0; }
__attribute__((noinline)) static void hide(void *&p) { __asm__ volatile("" : "+m"(p)); }

struct alignas(64) Wide {
  long v[8];
  Wide() { for (long &x : v) x = 1; }
  ~Wide() { ++destroyed; }
  static inline long destroyed;
};
struct Counted {
  long id = ++live;
  ~Counted() { --live; }
  static inline thread_local long live;
};

// Every form the compiler calls or a program can write.
extern "C" long new_forms() {
  static const size_t sizes[] = {0, 1, 16, 17, 1000, 1025, 70000, 262144, 5000000};
  for (size_t n : sizes) {
    char *a = (char *)::operator new(n), *b = (char *)::operator new[](n);
    CHECK(aligned(a, 16) && aligned(b, 16) && a != b);
    for (size_t i = 0; i < n; i += 97)
      a[i] = 1, b[i] = 2;
    if (n)
      a[n - 1] = 3, b[n - 1] = 4;
    for (size_t i = 0; i + 1 < n; i += 97)
      CHECK(a[i] == 1 && b[i] == 2);
    ::operator delete(a, n);
    ::operator delete[](b);
  }
  static const size_t alignments[] = {1, 32, 256, 4096};
  for (size_t al : alignments) {
    std::align_val_t v{al};
    void *p[8] = {
        ::operator new(100, v),
        ::operator new[](100, v),
        ::operator new(100, v, std::nothrow),
        ::operator new[](100, v, std::nothrow),
    };
    for (int i = 0; i < 4; i++)
      CHECK(aligned(p[i], al));
    ::operator delete(p[0], v);
    ::operator delete[](p[1], 100, v);
    ::operator delete(p[2], v, std::nothrow);
    ::operator delete[](p[3], v, std::nothrow);
  }
  Wide *w = new Wide, *ws = new Wide[3];
  CHECK(aligned(w, 64) && aligned(ws, 64) && ws[2].v[7] == 1);
  long before = Wide::destroyed;
  delete w;
  delete[] ws; // the array knows its length
  CHECK(Wide::destroyed == before + 4);

  Counted *c = new Counted[10];
  CHECK(Counted::live == 10 && c[9].id == 10);
  delete[] c;
  CHECK(Counted::live == 0);
  delete (Counted *)nullptr;
  ::operator delete[](nullptr);

  alignas(Counted) char room[sizeof(Counted)];
  Counted *in = new (room) Counted;
  CHECK((void *)in == room);
  in->~Counted();

  void *none = ::operator new((size_t)1 << 62, std::nothrow);
  hide(none);
  CHECK(!none);
  none = ::operator new[](~(size_t)0, std::nothrow);
  hide(none);
  CHECK(!none);
  none = ::operator new(~(size_t)0 - 100, std::align_val_t{64}, std::nothrow);
  hide(none);
  CHECK(!none);
  int *few = new (std::nothrow) int[4];
  CHECK(few);
  ::operator delete[](few, std::nothrow);
  return 0;
}

// Goroutines allocate and free each other's blocks.
struct Node {
  Node *next;
  long v[5];
};
static Node *shared;
extern "C" long new_churn(long seed) {
  Node *mine = nullptr;
  for (long i = 0; i < 2000; i++) {
    Node *n = new Node{mine, {seed, i, seed ^ i, 0, 0}};
    mine = n;
    if (i % 7 == 6) { // swap the list with what another left
      mine = __atomic_exchange_n(&shared, mine, __ATOMIC_ACQ_REL);
      while (Node *d = mine) {
        CHECK((d->v[0] ^ d->v[1]) == d->v[2]);
        mine = d->next;
        delete d;
      }
    }
  }
  while (Node *d = mine) {
    CHECK((d->v[0] ^ d->v[1]) == d->v[2]);
    mine = d->next;
    delete d;
  }
  return 0;
}

extern "C" long new_too_big() { return *(char *)::operator new((size_t)1 << 62); }

// Pure virtual functions.
struct Abstract {
  Abstract() { call(); }
  __attribute__((noinline)) void call() { f(); }
  virtual void f() = 0;
};
struct Concrete : Abstract {
  void f() override {}
};
extern "C" void new_pure() { Concrete c; }
