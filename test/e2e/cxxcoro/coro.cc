// C++20 coroutines, with the few declarations of <coroutine> they need.
namespace std {
template <class R, class...> struct coroutine_traits { using promise_type = typename R::promise_type; };
template <class P = void> struct coroutine_handle;
template <> struct coroutine_handle<void> {
  void *p = nullptr;
  static coroutine_handle from_address(void *a) noexcept { return {a}; }
  void *address() const noexcept { return p; }
  void resume() const { __builtin_coro_resume(p); }
  void destroy() const { __builtin_coro_destroy(p); }
  bool done() const { return __builtin_coro_done(p); }
};
template <class P> struct coroutine_handle {
  void *p = nullptr;
  static coroutine_handle from_promise(P &x) { return {__builtin_coro_promise((char *)&x, alignof(P), true)}; }
  static coroutine_handle from_address(void *a) noexcept { return {a}; }
  void *address() const noexcept { return p; }
  operator coroutine_handle<>() const noexcept { return {p}; }
  P &promise() const noexcept { return *(P *)__builtin_coro_promise(p, alignof(P), false); }
  void resume() const { __builtin_coro_resume(p); }
  void destroy() const { __builtin_coro_destroy(p); }
  bool done() const { return __builtin_coro_done(p); }
};
struct suspend_always {
  bool await_ready() const noexcept { return false; }
  template <class H> void await_suspend(H) const noexcept {}
  void await_resume() const noexcept {}
};
} // namespace std

__attribute__((noinline)) static long grow(long n) {
  volatile long pad[24];
  pad[n % 24] = n;
  return n ? grow(n - 1) + pad[n % 24] - n : 0;
}

struct Gen {
  struct promise_type {
    long v = 0;
    Gen get_return_object() { return {std::coroutine_handle<promise_type>::from_promise(*this)}; }
    std::suspend_always initial_suspend() { return {}; }
    std::suspend_always final_suspend() noexcept { return {}; }
    std::suspend_always yield_value(long x) { v = x; return {}; }
    void return_void() {}
    void unhandled_exception() {}
  };
  std::coroutine_handle<promise_type> h;
  ~Gen() { if (h.p) h.destroy(); }
  Gen(std::coroutine_handle<promise_type> h) : h(h) {}
  Gen(const Gen &) = delete;
  bool next() { h.resume(); return !h.done(); }
  long value() const { return h.promise().v; }
};

// The parameter is a local of the caller, and this frame is on the heap.
static Gen count(long &total, long n) {
  long own[3] = {1, 2, 3};
  long *p = &own[1];
  for (long i = 0; i < n; i++) {
    grow(30);
    total += i;
    *p += 1;
    co_yield i + own[1];
  }
}

// A task that awaits another. C++ passes control by tail calls (symmetric
// transfer); goc makes them calls, so the stack grows until a coroutine
// suspends to whoever called resume.
struct Task {
  struct promise_type {
    long v = 0;
    std::coroutine_handle<> back;
    Task get_return_object() { return {std::coroutine_handle<promise_type>::from_promise(*this)}; }
    std::suspend_always initial_suspend() { return {}; }
    struct Final {
      bool await_ready() noexcept { return false; }
      std::coroutine_handle<> await_suspend(std::coroutine_handle<promise_type> h) noexcept {
        return h.promise().back;
      }
      void await_resume() noexcept {}
    };
    Final final_suspend() noexcept { return {}; }
    void return_value(long x) { v = x; }
    void unhandled_exception() {}
  };
  std::coroutine_handle<promise_type> h;
  Task(std::coroutine_handle<promise_type> h) : h(h) {}
  ~Task() { h.destroy(); }
  bool await_ready() { return false; }
  std::coroutine_handle<> await_suspend(std::coroutine_handle<> c) { h.promise().back = c; return h; }
  long await_resume() { return h.promise().v; }
};
static Task leaf(long x) { grow(5); co_return x; }
static Task sum(long n) {
  long s = 0;
  for (long i = 0; i < n; i++)
    s += co_await leaf(i);
  co_return s;
}
static Gen drive(long n, long &out) { out = co_await sum(n); co_yield 1; }

extern "C" long coro_count(long n) {
  long total = 0, s = 0;
  Gen g = count(total, n);
  grow(60);
  while (g.next()) {
    grow(20);
    s += g.value();
  }
  return s * 1000000 + total;
}
extern "C" long coro_sum(long n) {
  long out = -1;
  Gen g = drive(n, out);
  g.next();
  grow(50);
  return out;
}

// A coroutine that a second goroutine resumes: its thread_locals are those of
// whoever runs it.
static thread_local long who;
static Gen where() {
  for (;;)
    co_yield who;
}
static Gen *moving;
extern "C" void coro_set(long id) { who = id; }
extern "C" void coro_make() {
  alignas(Gen) static char room[sizeof(Gen)];
  moving = (Gen *)room;
  auto h = where();
  moving->h = h.h;
  h.h.p = nullptr;
}
extern "C" long coro_where() { moving->next(); return moving->value(); }
