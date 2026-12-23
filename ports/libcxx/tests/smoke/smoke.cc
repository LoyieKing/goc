// The parts of libc++ that have code in the library, on many goroutines.
#include <algorithm>
#include <atomic>
#include <barrier>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <format>
#include <fstream>
#include <functional>
#include <future>
#include <iomanip>
#include <iostream>
#include <latch>
#include <locale>
#include <map>
#include <memory>
#include <memory_resource>
#include <mutex>
#include <optional>
#include <random>
#include <regex>
#include <semaphore>
#include <set>
#include <shared_mutex>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <variant>
#include <vector>

#define CHECK(c)     \
  do {               \
    if (!(c))        \
      return __LINE__; \
  } while (0)

static std::string greeting = "a global string, longer than the small ones";
static std::map<int, std::string> shared;
static std::shared_mutex shared_lock;
static std::mutex m;
static std::condition_variable cv;
static int turn;
static std::atomic<int> waited;
static thread_local std::vector<int> mine;

// Its formatter recurses deep enough to make the goroutine's stack grow, and
// with it move, in the middle of std::format (it does every time).
struct Deep {
  int depth;
};
static int deep(int n) {
  volatile char pad[512];
  pad[n % 512] = char(n);
  return n == 0 ? pad[0] : deep(n - 1) + pad[n % 512] - char(n);
}
template <>
struct std::formatter<Deep> : std::formatter<int> {
  auto format(Deep d, std::format_context &c) const { return std::formatter<int>::format(deep(d.depth), c); }
};
// The argument store, written by a callee into the caller's frame.
template <class... A>
__attribute__((noinline)) static auto store_of(A &...a) {
  return std::make_format_args(a...);
}

static int streams(int id) {
  std::ostringstream o;
  o << id << ' ' << 1.5 << ' ' << std::hex << 255 << ' ' << std::setw(6) << std::setfill('*') << "ab" << std::boolalpha << ' ' << true;
  CHECK(o.str() == std::to_string(id) + " 1.5 ff ****ab true");
  std::istringstream i("12 3.25 word");
  int a;
  double d;
  std::string w;
  CHECK((i >> a >> d >> w) && a == 12 && d == 3.25 && w == "word");
  CHECK(std::format("{:>5}|{:.3f}|{:#x}|{}", id, 3.14159, 48879, std::string("s")) == std::string(id < 10 ? "    " : "   ") + std::to_string(id) + "|3.142|0xbeef|s");
  // Arguments that point to locals, formatted after the stack moved. Here the
  // locals are on the shadow stack (their addresses reach calls); libc++'s own
  // tests of std::format found the case where they are not (ports/libcxx/build.py).
  char text[] = "local text";
  std::string_view view(text, 5);
  const char *p = text;
  Deep deep_arg{200 + id};
  auto store = store_of(deep_arg, p, view);
  CHECK(std::vformat("{} {} {}", std::format_args(store)) == "0 local text local");
  CHECK(std::format("{} {} {} {}", Deep{200 + id}, (const char *)text, view, Deep{id}) == "0 local text local 0");
  char b[40];
  auto r = std::to_chars(b, b + 40, 0.1);
  CHECK(std::string(b, r.ptr) == "0.1");
  int n;
  CHECK(std::from_chars("-77x", &"-77x"[4], n).ec == std::errc() && n == -77);
  std::regex re("(\\w+)@(\\w+)\\.com");
  std::smatch sm;
  std::string s = "to user@example.com now";
  CHECK(std::regex_search(s, sm, re) && sm[1] == "user" && sm[2] == "example");
  return 0;
}

static int containers(int id) {
  std::mt19937 rng(id);
  std::set<int> t;
  std::unordered_map<std::string, int> u;
  std::vector<std::string> v;
  std::deque<std::unique_ptr<int>> q;
  for (int i = 0; i < 2000; i++) {
    int x = rng() % 1000;
    t.insert(x);
    u[std::to_string(x)]++;
    v.push_back(std::string(x % 40, 'a' + x % 26));
    q.push_back(std::make_unique<int>(x));
    if (i % 3 == 0)
      q.pop_front();
  }
  CHECK(t.size() == u.size() && std::is_sorted(t.begin(), t.end()));
  std::sort(v.begin(), v.end(), [](const std::string &a, const std::string &b) { return a.size() != b.size() ? a.size() < b.size() : a < b; });
  CHECK(std::adjacent_find(v.begin(), v.end(), [](auto &a, auto &b) { return a.size() > b.size(); }) == v.end());
  std::pmr::monotonic_buffer_resource pool;
  std::pmr::vector<int> pv(&pool);
  for (int i = 0; i < 1000; i++)
    pv.push_back(i);
  CHECK(pv[999] == 999);
  std::variant<int, std::string> var = "text";
  CHECK(std::visit([](auto &x) -> size_t { return sizeof x; }, var) == sizeof(std::string));
  std::function<int(int)> f = [&](int k) { return k <= 1 ? 1 : k * f(k - 1); };
  CHECK(f(10) == 3628800);
  auto p = std::make_shared<std::string>("counted");
  std::weak_ptr<std::string> w = p;
  CHECK(w.lock() && p.use_count() == 2); // the temporary counts
  p.reset();
  CHECK(w.expired());
  return 0;
}

static int threads(int id) {
  for (int i = 0; i < 100; i++) {
    mine.push_back(i);
    if (i % 10 == 0) {
      std::unique_lock l(shared_lock);
      shared[id * 1000 + i] = greeting;
    } else {
      std::shared_lock l(shared_lock);
      auto it = shared.find(id * 1000 + i - i % 10);
      CHECK(it != shared.end() && it->second == greeting);
    }
  }
  CHECK(mine.size() == 100);
  int sum = 0;
  std::vector<std::thread> ts;
  std::latch done(4);
  std::counting_semaphore<2> sem(2);
  std::barrier bar(4);
  std::mutex sm;
  for (int i = 0; i < 4; i++)
    ts.emplace_back([&, i] {
      bar.arrive_and_wait();
      sem.acquire();
      {
        std::lock_guard g(sm);
        sum += i;
      }
      sem.release();
      done.count_down();
    });
  done.wait();
  CHECK(sum == 6);
  for (auto &t : ts)
    t.join();
  auto fut = std::async(std::launch::async, [id] { return id * 2; });
  std::promise<std::string> pr;
  auto pf = pr.get_future();
  std::thread t([&] { pr.set_value("done"); });
  CHECK(fut.get() == id * 2 && pf.get() == "done");
  t.join();
  std::atomic<int> flag{0};
  std::thread n([&] { flag = 1; flag.notify_all(); });
  flag.wait(0);
  n.join();
  auto t0 = std::chrono::steady_clock::now();
  std::this_thread::sleep_for(std::chrono::milliseconds(5));
  CHECK(std::chrono::steady_clock::now() - t0 >= std::chrono::milliseconds(5));
  // One after the other, by number.
  std::unique_lock l(m);
  cv.wait(l, [&] { return turn == id; });
  turn++;
  cv.notify_all();
  return 0;
}

extern "C" int smoke(int id) {
  if (int r = streams(id))
    return r;
  if (int r = containers(id))
    return r;
  if (int r = threads(id))
    return r;
  waited++;
  return 0;
}

extern "C" int smokeEnd() {
  CHECK(waited == 32 && turn == 32 && shared.size() == 320);
  std::cout << "cout works: " << std::fixed << std::setprecision(2) << 2.5 << std::endl;
  std::cerr << "cerr works\n";
  char name[] = "/tmp/goc-smoke-XXXXXX";
  int fd = mkstemp(name);
  CHECK(fd >= 0);
  {
    std::ofstream f(name);
    f << "line one\nline two\n";
  }
  std::ifstream f(name);
  std::string l;
  int lines = 0;
  while (std::getline(f, l))
    lines++;
  std::remove(name);
  CHECK(lines == 2);
  return 0;
}
