#include "tls.h"
#include "goc.h"
extern "C" {
__go_extern("main.churn") void go_churn(long n);
}

long made, gone;

__attribute__((noinline)) static long grow(long n) {
  volatile long pad[30];
  pad[n % 30] = n;
  return n ? grow(n - 1) + pad[n % 30] - n : 0;
}

static thread_local long zero;
static thread_local long counter = 1000;
static thread_local long table[4] = {1, 2, 3, 4};
static thread_local long *const me = &counter; // dynamic: an address per goroutine
alignas(256) static thread_local char aligned[300];

#define CHECK(c) do { if (!(c)) return __LINE__; } while (0)

// Everything as if no goroutine had been here before; then leaves a mess.
extern "C" long tls_run(long id, long rounds) {
  CHECK(zero == 0 && counter == 1000 && table[0] == 1 && table[3] == 4);
  CHECK(plainShared == 77 && inlineTls == 5 && PerType<long>::v == 9 && c_tls == 3);
  CHECK(PerType<short>::v == 9);
  CHECK(shared.uses == 0 && shared.self == &shared && shared.pad[5] == 6);
  CHECK(((unsigned long)aligned & 255) == 0 && aligned[0] == 0 && aligned[299] == 0);
  CHECK(me == &counter);
  long *c = &counter, *z = &zero, *p = &plainShared, *t = &c_tls;
  Obj *o = &shared;
  for (long i = 1; i <= rounds; i++) {
    counter += id;
    ++zero;
    plainShared -= id;
    ++shared.uses;
    ++inlineTls;
    ++PerType<long>::v;
    ++c_tls;
    grow(100);
    go_churn(i); // may continue on another thread
    CHECK(c == &counter && z == &zero && p == &plainShared && o == &shared && t == &c_tls);
    CHECK(*c == 1000 + i * id && *z == i && *p == 77 - i * id && o->uses == i && *t == 3 + i);
    CHECK(*(long *)lib_inline_addr() == 5 + i && lib_inline_addr() == &inlineTls);
  }
  for (char &a : aligned)
    a = 1;
  table[0] = table[3] = -1;
  return 0;
}
extern "C" long tls_made() { return __atomic_load_n(&made, __ATOMIC_RELAXED); }
extern "C" long tls_gone() { return __atomic_load_n(&gone, __ATOMIC_RELAXED); }

// A pointer another goroutine may use while this one lives.
extern "C" long *tls_address() { return &counter; }
extern "C" long tls_read(long *p) { return *p; }

// Destruction in reverse order, with the goroutine's own variables.
struct Last {
  long v = 1; // the file's thread_locals are all constructed at once
  ~Last();
};
static long log, order_ok;
static thread_local long seen = 0;
static thread_local Last first, second;
Last::~Last() {
  if (!seen) // a goroutine that did not call tls_order
    return;
  if (this == &second) {
    log = seen * 10 + 2;
  } else if (this == &first) {
    log = log * 10 + 1;
    __atomic_store_n(&order_ok, log, __ATOMIC_RELEASE);
  }
}
extern "C" void tls_order(long n) {
  seen = first.v * second.v * n;
}
extern "C" long tls_order_log() { return __atomic_load_n(&order_ok, __ATOMIC_ACQUIRE); }

// Function-local, constructed on first use in each goroutine.
extern "C" long tls_local() {
  static thread_local Obj o;
  return ++o.uses;
}

// goc_tls_finish: destroyed here and now, in this function's thread_locals
// too; everything starts anew at the same addresses.
extern "C" long tls_finish() {
  long before = tls_gone(), *c = &counter;
  Obj *o = &shared;
  tls_local();
  counter = 5;
  ++shared.uses;
  ++c_tls;
  goc_tls_finish();
  CHECK(tls_gone() == before + 2);
  CHECK(c == &counter && *c == 1000 && table[3] == 4 && c_tls == 3 && inlineTls == 5);
  CHECK(o == &shared && shared.uses == 0 && shared.self == o && shared.pad[5] == 6);
  CHECK(tls_local() == 1);
  goc_tls_finish();
  goc_tls_finish();
  CHECK(tls_gone() == before + 4);
  return 0;
}
extern "C" void tls_reap() { goc_tls_reap(); }
extern "C" long tls_shared_uses() { return ++shared.uses; }
