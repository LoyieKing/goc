int add(int a, int b) { return a + b; }
namespace n {
int only(int a) { return a; }
}
extern "C" int fine(int a) { return add(a, n::only(a)); }
