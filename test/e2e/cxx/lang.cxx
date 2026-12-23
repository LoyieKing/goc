#include "lib/shared.h"
#include "test.h"

extern "C" long from_cxx(long x) { return x * 3; }
extern "C" void *cxx_shared() { return &sharedVar; }
extern "C" long cxx_bump() { return bumpShared(); }
extern "C" long cxx_vtable(long n) {
  Shape *s = makeScaled(n);
  long r = s->area() + n;
  delete s;
  return r;
}

// Recurses through frames of a few hundred bytes: the stack grows, so it
// moves, with everything above it.
__attribute__((noinline)) long grow(int depth) {
  volatile long pad[40];
  pad[depth % 40] = depth;
  if (depth == 0)
    return pad[0];
  return grow(depth - 1) + pad[depth % 40] - depth;
}
__attribute__((noinline)) void opaque(void *) { grow(60); }

// --- this, on the stack ---------------------------------------------------
struct Acc {
  long sum = 0;
  Acc *self = this; // the object holds its own address
  Acc &add(long x) {
    grow(20);
    sum += x;
    return *this;
  }
  __attribute__((noinline)) long read() const {
    grow(40);
    return self->sum;
  }
};
long testThis(long s) {
  Acc a;
  a.add(s).add(1).add(2);
  CHECK(a.self == &a);
  CHECK(a.read() == s + 3);
  return 0;
}

// --- references, lambdas ----------------------------------------------------
template <class F> __attribute__((noinline)) long apply(F &&f, long n) {
  long r = 0;
  for (long i = 0; i < n; i++) {
    grow(25);
    r += f(i);
  }
  return r;
}
long testLambda(long s) {
  long total = 0, k = s;
  auto by_ref = [&](long i) { total += i + k; return total; };
  apply(by_ref, 5);
  CHECK(total == 10 + 5 * k);
  auto by_val = [total, k](long i) { return total + k + i; };
  CHECK(apply(by_val, 2) == 2 * (total + k) + 1);
  auto nested = [&] { return apply([&](long i) { return i * k + total; }, 3); };
  CHECK(nested() == 3 * k + 3 * total);
  // A lambda that captured a lambda: apply reads total's address from by_ref,
  // by_ref's from through, and keeps both in registers while it calls grow.
  long before = total;
  auto through = [&](long i) { return by_ref(i) + k; };
  apply(through, 4);
  CHECK(total == before + 6 + 4 * k);
  long (*plain)(long) = [](long x) { return x + 1; };
  CHECK(plain(s) == s + 1);
  auto counter = [n = s]() mutable { return ++n; };
  counter();
  CHECK(counter() == s + 2);
  return 0;
}
__attribute__((noinline)) void setThrough(long &r, const long &v) {
  grow(50);
  r = v;
  grow(50);
  r += v;
}
long testReference(long s) {
  long x = 1;
  setThrough(x, s);
  CHECK(x == 2 * s);
  setThrough(x, x);
  CHECK(x == 4 * s);
  long arr[4] = {s, s + 1, s + 2, s + 3};
  long t = 0;
  for (long &e : arr) {
    grow(10);
    e *= 2;
    t += e;
  }
  CHECK(t == 8 * s + 12);
  const long &temp = s + 5; // the temporary lives as long as the reference
  grow(60);
  CHECK(temp == s + 5);
  return 0;
}

// --- objects returned, moved and copied -------------------------------------
struct Buf {
  long *p;
  long n;
  static long live() { return __atomic_load_n(&liveCount, __ATOMIC_RELAXED); }
  static inline long liveCount = 0;
  explicit Buf(long n, long v) : p(new long[n]), n(n) {
    __atomic_fetch_add(&liveCount, 1, __ATOMIC_RELAXED);
    for (long i = 0; i < n; i++)
      p[i] = v + i;
  }
  Buf(const Buf &o) : p(new long[o.n]), n(o.n) {
    __atomic_fetch_add(&liveCount, 1, __ATOMIC_RELAXED);
    grow(15);
    for (long i = 0; i < n; i++)
      p[i] = o.p[i];
  }
  Buf(Buf &&o) noexcept : p(o.p), n(o.n) {
    __atomic_fetch_add(&liveCount, 1, __ATOMIC_RELAXED);
    grow(15);
    o.p = nullptr;
    o.n = 0;
  }
  Buf &operator=(Buf o) {
    grow(15);
    long *t = p;
    p = o.p;
    o.p = t;
    long m = n;
    n = o.n;
    o.n = m;
    return *this;
  }
  ~Buf() {
    grow(5);
    delete[] p;
    __atomic_fetch_add(&liveCount, -1, __ATOMIC_RELAXED);
  }
  long sum() const {
    long s = 0;
    for (long i = 0; i < n; i++)
      s += p[i];
    return s;
  }
};
Buf &&move(Buf &b) { return static_cast<Buf &&>(b); }
__attribute__((noinline)) Buf makeBuf(long n, long v, bool other) {
  Buf a(n, v), b(n + 1, v);
  grow(30);
  if (other)
    return b;
  return a;
}
__attribute__((noinline)) long takeByValue(Buf b, Buf c) {
  grow(40);
  return b.sum() - c.sum();
}
long testObjects(long s) {
  Buf a = makeBuf(4, s, false);
  CHECK(a.sum() == 4 * s + 6);
  Buf b = makeBuf(4, s, true);
  CHECK(b.sum() == 5 * s + 10);
  Buf c = a;
  CHECK(takeByValue(c, move(a)) == 0 && a.p == nullptr);
  a = b;
  CHECK(a.sum() == b.sum() && a.p != b.p);
  a = makeBuf(2, s, false);
  CHECK(a.sum() == 2 * s + 1);
  return 0;
}

// A larger class returned through a hidden pointer, with a pointer to itself.
struct Big {
  long v[12];
  Big *me;
  Big(long s) : me(this) {
    for (int i = 0; i < 12; i++)
      v[i] = s + i;
  }
  Big(const Big &o) : me(this) {
    grow(20);
    for (int i = 0; i < 12; i++)
      v[i] = o.v[i];
  }
};
__attribute__((noinline)) Big makeBig(long s) {
  Big b(s);
  grow(30);
  b.v[0]++;
  return b;
}
__attribute__((noinline)) Big passBig(Big b, int n) {
  if (n)
    return passBig(b, n - 1);
  grow(30);
  return b;
}
long testSret(long s) {
  Big b = makeBig(s);
  CHECK(b.v[0] == s + 1 && b.v[11] == s + 11 && b.me == &b);
  Big c = passBig(b, 5);
  CHECK(c.v[0] == s + 1 && c.v[11] == s + 11 && c.me == &c);
  return 0;
}

// --- virtual functions, multiple and virtual bases ----------------------------
struct A {
  long a = 1;
  virtual long fa() { return a; }
  virtual ~A() {}
};
struct B {
  long b = 2;
  virtual long fb() { return b; }
  virtual ~B() {}
};
struct V {
  long v = 3;
  virtual long fv() { return v; }
};
struct C : A, B, virtual V {
  long c;
  explicit C(long c) : c(c) {}
  long fa() override { return c + a; }
  long fb() override { grow(20); return c + b; } // through a this-adjusting thunk
  long fv() override { grow(20); return c + v; } // ... a virtual-base one
};
__attribute__((noinline)) long callB(B &b) { return b.fb(); }
__attribute__((noinline)) long callV(V *v) { return v->fv(); }
long testVirtual(long s) {
  C c(s);
  CHECK(static_cast<A &>(c).fa() == s + 1);
  CHECK(callB(c) == s + 2);
  CHECK(callV(&c) == s + 3);
  B *b = new C(s);
  CHECK(callB(*b) == s + 2);
  delete b; // the destructor through B's vtable
  Scaled<3> sc(s);
  CHECK(sc.twice() == 6 * s);
  return 0;
}

// --- pointers to members --------------------------------------------------------
struct M {
  long x = 0, y = 0;
  long plus(long k) { grow(20); return x + k; }
  virtual long times(long k) { grow(20); return x * k; }
};
struct M2 : M {
  long times(long k) override { return -x * k; }
};
__attribute__((noinline)) long callM(M &m, long (M::*f)(long), long k) { return (m.*f)(k); }
__attribute__((noinline)) void setM(M *m, long M::*d, long v) { grow(20); m->*d = v; }
long testMembers(long s) {
  M m;
  setM(&m, &M::x, s);
  setM(&m, &M::y, 7);
  CHECK(m.x == s && m.y == 7);
  CHECK(callM(m, &M::plus, 4) == s + 4);
  CHECK(callM(m, &M::times, 3) == 3 * s);
  M2 n;
  n.x = s;
  CHECK(callM(n, &M::times, 3) == -3 * s);
  return 0;
}

// --- templates ------------------------------------------------------------------
template <class... T> long sumAll(T... t) { return (0 + ... + t); }
template <class T, int N> struct Array {
  T v[N];
  T *begin() { return v; }
  T *end() { return v + N; }
  template <class F> Array map(F f) {
    Array r;
    for (int i = 0; i < N; i++)
      r.v[i] = f(v[i]);
    return r;
  }
};
template <class T> struct List { // nodes linked through the stack
  T v;
  List *next;
};
template <class T> __attribute__((noinline)) T total(List<T> *l) {
  T s = 0;
  for (; l; l = l->next) {
    grow(8);
    s += l->v;
  }
  return s;
}
template <class T> T recurse(List<T> *up, int n) {
  List<T> here{(T)n, up};
  return n ? recurse(&here, n - 1) : total(&here);
}
long testTemplates(long s) {
  CHECK(sumAll(s, 1, 2L, (short)3) == s + 6);
  Array<long, 5> a{{s, 1, 2, 3, 4}};
  long t = 0;
  for (long x : a.map([&](long x) { grow(10); return x * 2 + s; }))
    t += x;
  CHECK(t == 7 * s + 20);
  CHECK(recurse<long>(nullptr, 10) == 55);
  CHECK(recurse<int>(nullptr, 10) == 55);
  return 0;
}

// --- a scope's destructors ----------------------------------------------------------
struct Guard {
  long &r;
  long k;
  Guard(long &r, long k) : r(r), k(k) {}
  ~Guard() {
    grow(20);
    r = r * 10 + k;
  }
};
__attribute__((noinline)) long scopes(int how, long &out) {
  Guard g1(out, 1);
  for (int i = 0; i < 3; i++) {
    Guard g2(out, 2);
    if (how == 1)
      return 5;
    if (how == 2)
      break;
  }
  Guard g3(out, 3);
  return 6;
}
long testScopes(long) {
  long r = 0;
  CHECK(scopes(0, r) == 6 && r == 22231);
  r = 0;
  CHECK(scopes(1, r) == 5 && r == 21);
  r = 0;
  CHECK(scopes(2, r) == 6 && r == 231);
  return 0;
}

// The address of a local leaves the function: it must stay valid for others.
struct Node {
  Node *prev;
  long v;
};
thread_local Node *chain;
__attribute__((noinline)) long walk() {
  long s = 0;
  for (Node *n = chain; n; n = n->prev)
    s += n->v;
  return s;
}
__attribute__((noinline)) long push(int n) {
  Node here{chain, n};
  chain = &here;
  opaque(&here);
  long r = n ? push(n - 1) : walk();
  chain = here.prev;
  return r;
}
long testEscape(long) {
  CHECK(push(20) == 210);
  CHECK(chain == nullptr);
  return 0;
}

static const struct {
  const char *name;
  long (*fn)(long);
} tests[] = {
    {"this", testThis},       {"lambda", testLambda},   {"reference", testReference},
    {"objects", testObjects}, {"sret", testSret},       {"virtual", testVirtual},
    {"members", testMembers}, {"templates", testTemplates}, {"scopes", testScopes},
    {"escape", testEscape},
};

constexpr long own = sizeof tests / sizeof *tests;

extern "C" const char *cxx_name(long i) { return i < own ? tests[i].name : moreTests[i - own].name; }
extern "C" long cxx_run(long seed) {
  for (long i = 0; i < own || moreTests[i - own].name; i++)
    if (long line = (i < own ? tests[i].fn : moreTests[i - own].fn)(seed))
      return i << 32 | line;
  return 0;
}
