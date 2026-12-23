// More of the language: C++17/20, calling conventions of classes, covariant
// thunks, unions, type erasure.
#include "test.h"

long grow(int depth); // lang.cxx
extern long zeroOnly[4]; // zero.cc
inline void *operator new(__SIZE_TYPE__, void *p) noexcept { return p; }

namespace {

// Classes in registers, in memory, by value with and without a copy
// constructor.
struct Two { long a, b; };
struct Fl { double x, y, z; };
struct Mixed { long a; double d; };
struct Ref { long &r; };
struct NonTrivial {
  long v;
  NonTrivial *at = this;
  NonTrivial(long v) : v(v) {}
  NonTrivial(const NonTrivial &o) : v(o.v) { grow(10); }
  ~NonTrivial() { v = -1; }
};
struct Large { long v[9]; };
struct Empty {};

__attribute__((noinline)) long params(Two t, Fl f, Mixed m, Ref r, NonTrivial n, Large l, Empty,
                                      long x, NonTrivial n2, Large l2, Ref r2) {
  grow(50);
  r.r += 1;
  r2.r += 2;
  if (n.at != &n || n2.at != &n2)
    return -1;
  return t.a + t.b + (long)(f.x + f.y + f.z) + m.a + (long)m.d + n.v + l.v[8] + x + n2.v + l2.v[0];
}
__attribute__((noinline)) Ref makeRef(long &x) { grow(20); return {x}; }
__attribute__((noinline)) NonTrivial makeNT(long v) { grow(20); return NonTrivial(v); }
__attribute__((noinline)) Mixed makeMixed(long v) { grow(20); return {v, v + 0.5}; }

long testParams(long s) {
  long a = 0, b = 0;
  Large l{{1, 2, 3, 4, 5, 6, 7, 8, 9}};
  NonTrivial n(s);
  long r = params({s, 1}, {1.5, 2.5, 3}, {4, 5.5}, {a}, n, l, {}, 100, s + 1, l, {b});
  CHECK(r == s + 1 + 7 + 4 + 5 + s + 9 + 100 + s + 1 + 1);
  CHECK(a == 1 && b == 2 && n.v == s);
  Ref ref = makeRef(a);
  grow(60);
  ref.r = s;
  CHECK(a == s && &ref.r == &a);
  NonTrivial m = makeNT(s);
  CHECK(m.v == s && m.at == &m);
  auto [i, d] = makeMixed(s);
  CHECK(i == s && d == s + 0.5);
  return 0;
}

// Covariant results: the thunk adjusts what the function returns.
struct Pad { long p = 9; virtual ~Pad() = default; };
struct Base { long b = 1; virtual ~Base() = default; virtual Base *self() { grow(15); return this; } };
struct Derived : Pad, Base {
  long d = 2;
  Derived *self() override { grow(15); return this; }
};
struct VB : virtual Base { long e = 3; VB *self() override { grow(15); return this; } };
struct Last : Two, Derived { Last *self() override { grow(15); return this; } };
__attribute__((noinline)) Base *selfOf(Base *b) { return b->self(); }
long testCovariant(long) {
  Derived d;
  CHECK(selfOf(&d) == static_cast<Base *>(&d));
  CHECK(static_cast<Derived *>(selfOf(&d))->d == 2);
  VB v;
  CHECK(selfOf(&v) == static_cast<Base *>(&v) && v.self()->e == 3);
  Last *x = new Last;
  CHECK(selfOf(x) == static_cast<Base *>(x));
  CHECK(static_cast<Derived *>(x)->self() == x);
  delete x;
  return 0;
}

// Constructors that inherit, delegate, and take initialisers from members.
struct Chain {
  long x, y;
  Chain(long x, long y) : x(x), y(y) {}
  explicit Chain(long x) : Chain(x, x + 1) { grow(10); y++; }
};
struct Heir : Chain {
  using Chain::Chain;
  long z = x + y;
  const long &rz = z;
};
long testConstructors(long s) {
  Heir h(s);
  grow(40);
  CHECK(h.x == s && h.y == s + 2 && h.z == 2 * s + 2 && &h.rz == &h.z && h.rz == h.z);
  Heir *p = new Heir(1, 2), copy = *p;
  CHECK(copy.z == 3 && &copy.rz == &p->z);
  delete p;
  return 0;
}

// constexpr, consteval, concepts, if constexpr, fold expressions, CTAD.
template <class T> concept Addable = requires(T a) { a + a; };
template <Addable T> constexpr T twice(T a) { return a + a; }
consteval long factorial(long n) { return n ? n * factorial(n - 1) : 1; }
constinit long constant = factorial(10);
template <class T, class... R> long depth(T *, R *...) {
  if constexpr (sizeof...(R) == 0)
    return 1;
  else
    return 1 + sizeof(T) * 0 + 1 * sizeof...(R);
}
template <class T> struct Holder {
  T v;
  Holder(T v) : v(v) {}
  template <class U> auto operator+(const Holder<U> &o) const { return Holder<decltype(v + o.v)>(v + o.v); }
  auto operator<=>(const Holder &) const = delete;
};
long testModern(long s) {
  CHECK(constant == 3628800 && twice(s) == 2 * s);
  CHECK(depth(&s, &constant, &s) == 3);
  Holder a(s);
  Holder b(0.5);
  CHECK((a + b).v == s + 0.5);
  if (long t = s * 2; t == s + s)
    s = t;
  auto rec = [](auto self, long n) -> long { return n ? grow(3) * 0 + n + self(self, n - 1) : 0; };
  CHECK(rec(rec, 30) == 465);
  return 0;
}

// A union with members that have constructors; bit-fields; member arrays.
struct Variant {
  enum { Num, Node } tag;
  union {
    long num;
    NonTrivial node;
  };
  Variant(long n) : tag(Num), num(n) {}
  Variant(NonTrivial n) : tag(Node), node(n) {}
  ~Variant() {
    if (tag == Node)
      node.~NonTrivial();
  }
  long get() const { return tag == Num ? num : node.at == &node ? node.v : -1; }
};
struct Bits { unsigned long lo : 7, mid : 30, hi : 27; };
long testUnions(long s) {
  Variant a(s), b{NonTrivial(s + 1)};
  grow(50);
  CHECK(a.get() == s && b.get() == s + 1);
  Bits x{};
  x.mid = (unsigned long)s;
  x.hi = 5;
  grow(20);
  CHECK(x.mid == (unsigned long)s && x.hi == 5 && x.lo == 0);
  Variant many[3] = {1, NonTrivial(2), 3};
  grow(50);
  CHECK(many[0].get() + many[1].get() + many[2].get() == 6);
  return 0;
}

// Type erasure as std::function does it: a small object kept inside, or on
// the heap, and called through a function pointer.
template <class> struct Function;
template <class R, class... A> struct Function<R(A...)> {
  alignas(8) char room[24];
  R (*call)(void *, A...) = nullptr;
  void (*destroy)(void *) = nullptr;
  template <class F> Function(F f) {
    if constexpr (sizeof(F) <= sizeof room) {
      new (room) F(f);
      call = [](void *p, A... a) -> R { return (*static_cast<F *>(p))(a...); };
      destroy = [](void *p) { static_cast<F *>(p)->~F(); };
    } else {
      *(F **)(void *)room = new F(f);
      call = [](void *p, A... a) -> R { return (**static_cast<F **>(p))(a...); };
      destroy = [](void *p) { delete *static_cast<F **>(p); };
    }
  }
  Function(const Function &) = delete;
  ~Function() { destroy(room); }
  R operator()(A... a) { return call(room, a...); }
};
__attribute__((noinline)) long callTwice(Function<long(long)> &f, long x) { grow(40); return f(x) + f(x + 1); }
long testFunction(long s) {
  long n = 0, w[5] = {s, 1, 2, 3, 4};
  Function<long(long)> small([&n](long x) { grow(20); return n += x; });
  CHECK(callTwice(small, s) == s + (2 * s + 1) && n == 2 * s + 1);
  Function<long(long)> large([w, &n](long x) { grow(20); return w[0] + w[4] + x + n; });
  CHECK(callTwice(large, 0) == 2 * (s + 4 + n) + 1);
  return 0;
}

// Intrusive list with a sentinel inside a stack object: pointers to itself,
// and from heap nodes back to the stack.
struct Link {
  Link *prev = this, *next = this;
  void insert(Link *l) {
    l->prev = prev;
    l->next = this;
    prev->next = l;
    prev = l;
  }
};
struct Elem : Link { long v; explicit Elem(long v) : v(v) {} };
struct Queue {
  Link head;
  __attribute__((noinline)) void push(long v) { grow(10); head.insert(new Elem(v)); }
  long drain() {
    long s = 0;
    for (Link *l = head.next; l != &head;) {
      grow(10);
      Elem *e = static_cast<Elem *>(l);
      s = s * 10 + e->v;
      l = l->next;
      delete e;
    }
    return s;
  }
};
long testSentinel(long) {
  Queue q;
  for (long i = 1; i <= 5; i++)
    q.push(i);
  grow(60);
  CHECK(q.drain() == 12345);
  return 0;
}

// Small classes with a pointer, passed and returned in registers, copied into
// members of heap objects: iterators, handles, spans.
struct Iter {
  long *p;
  long &operator*() const { return *p; }
  Iter &operator++() { ++p; return *this; }
  bool operator!=(Iter o) const { return p != o.p; }
};
struct Span {
  long *p;
  long n;
  Iter begin() const { return {p}; }
  Iter end() const { return {p + n}; }
};
struct Cursor {
  Iter at;
  Span all;
  Iter *cell;
  Cursor(Iter at, Span all) : at(at), all(all), cell(&this->at) {}
  void set(Iter i) { at = i; }
};
__attribute__((noinline)) Iter find(Span s, long v) {
  grow(15);
  for (Iter i = s.begin(); i != s.end(); ++i)
    if (*i == v)
      return i;
  return s.end();
}
__attribute__((noinline)) Span tail(Span s, long n) { grow(15); return {s.p + n, s.n - n}; }
__attribute__((noinline)) Cursor *makeCursor(Span s, long v) { return new Cursor(find(s, v), tail(s, 1)); }
long testIterators(long s) {
  long v[6] = {s, s + 1, s + 2, s + 3, s + 4, s + 5};
  Span all{v, 6};
  Cursor *c = makeCursor(all, s + 3);
  grow(60);
  CHECK(*c->at == s + 3 && c->cell == &c->at && c->all.n == 5 && *c->all.begin() == s + 1);
  *c->at = -7;
  CHECK(v[3] == -7);
  c->set(find(c->all, s + 5));
  grow(60);
  CHECK(c->at.p == &v[5] && **c->cell == s + 5);
  Cursor local(find(all, s + 1), tail(all, 2)), copy = local;
  grow(60);
  CHECK(*local.at == s + 1 && copy.all.p == &v[2] && copy.cell == &local.at);
  long t = 0;
  for (long &x : tail(all, 4)) {
    grow(20);
    t += x;
  }
  CHECK(t == 2 * s + 9);
  delete c;
  return 0;
}

// Atomics on a local that another frame changes.
__attribute__((noinline)) void bump(long *p) { grow(10); __atomic_fetch_add(p, 3, __ATOMIC_SEQ_CST); }
__attribute__((noinline)) long va(int n, ...) {
  __builtin_va_list l;
  __builtin_va_start(l, n);
  long s = 0;
  for (int i = 0; i < n; i++) {
    long *p = __builtin_va_arg(l, long *);
    bump(p);
    s += *p;
  }
  __builtin_va_end(l);
  return s;
}
long testVarargs(long s) {
  CHECK(zeroOnly[3] == 0);
  long a = s, b = 1;
  CHECK(va(12, &a, &b, &a, &b, &a, &b, &a, &b, &a, &b, &a, &b) == 6 * s + 6 + 2 * 3 * 21);
  CHECK(a == s + 18 && b == 19);
  return 0;
}

// The Go linker aligns data by its size, to 32 bytes at most.
alignas(128) long aligned128[3] = {1, 2, 3};
alignas(4096) const char alignedPage[5] = "page";
alignas(64) char alignedChar;
alignas(256) static long alignedStatic = 7;
inline long &alignedLocal() {
  alignas(512) static long v = 9;
  return v;
}
__attribute__((noinline)) unsigned long addressOf(const volatile void *p) {
  asm("" : "+r"(p)); // the compiler believes the declaration
  return reinterpret_cast<unsigned long>(p);
}
long testAlignment(long) {
  CHECK(addressOf(aligned128) % 128 == 0 && aligned128[2] == 3);
  CHECK(addressOf(alignedPage) % 4096 == 0 && alignedPage[4] == 0);
  CHECK(addressOf(&alignedChar) % 64 == 0);
  CHECK(addressOf(&alignedStatic) % 256 == 0 && ++alignedStatic >= 8);
  CHECK(addressOf(&alignedLocal()) % 512 == 0 && alignedLocal() == 9);
  return 0;
}

// Constants added to the address of a function end up in its relocation.
void here() {}
__attribute__((noinline)) unsigned long roundUp(unsigned long to) {
  return (reinterpret_cast<unsigned long>(&here) + to - 1) & -to;
}
__attribute__((noinline)) bool outsideSmall() { return reinterpret_cast<unsigned long>(&here) - 1 > 78; }
__attribute__((noinline)) unsigned long hereAddress() { return reinterpret_cast<unsigned long>(&here); }

// LLVM names a block after the function inlined before it. A name longer than
// its limit (1024 by default) must be readable by every tool goc runs.
#define T10(x) x x x x x x x x x x
static long longName(long x) __asm__(T10(T10("tttttttttttt")));
__attribute__((always_inline)) static inline long longName(long x) {
  if (x & 1)
    bump(&x);
  return x + 1;
}
__attribute__((noinline)) long callLongName(long x) { return longName(x) * 2; }
long testLongNames(long s) {
  CHECK(callLongName(2 * s) == 4 * s + 2 && callLongName(2 * s + 1) == 4 * s + 10);
  return 0;
}

long testFunctionOffsets(long) {
  unsigned long f = hereAddress(), g = reinterpret_cast<unsigned long>(&here);
  CHECK(((g + 1) & ~1ul) == ((f + 1) & ~1ul));
  CHECK(outsideSmall());
  CHECK(((g + 4095) & ~4095ul) == roundUp(4096) && roundUp(4096) - f < 4096);
  return 0;
}
} // namespace

extern const MoreTest moreTests[] = {
    {"params", testParams},     {"covariant", testCovariant}, {"constructors", testConstructors},
    {"modern", testModern},     {"unions", testUnions},       {"function", testFunction},
    {"sentinel", testSentinel}, {"varargs", testVarargs},
    {"function offsets", testFunctionOffsets}, {"long names", testLongNames},
    {"iterators", testIterators}, {"alignment", testAlignment}, {nullptr, nullptr},
};
