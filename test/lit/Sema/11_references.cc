// The address of a reference is that of the object it names, and a lambda's
// capture is where the closure is: neither is a stack address by itself.
#include "goc.h"

struct Item { int key; Item *next; };
struct List { Item items[4]; const Item *begin() const { return items; }
              const Item *end() const { return items + 4; } };

const Item *find(const List &l, int key) {
  for (const Item &i : l)
    if (i.key == key)
      return &i;
  return nullptr;
}
Item *head;
void link(Item &i) { head = &i; }
Item *moved(Item &&i) { return &i; }
template <class T> T *address(T &t) { return &t; }
template <class T> auto same(T t) { return &t; }
int *use(int &i) { return address(i); }
int *instance(int &i) { return same<int &>(i); }
int *captured(int *out) {
  int local = *out;
  auto f = [local]() mutable { return ++local, &local; };
  auto g = [&] { return &local; };
  return *f() == *g() ? out : nullptr;
}

#ifdef BAD
int *plain(int i) { return &i; }
int *made() { return same<int>(1); }
int *inner() { return [] { int i = 1; return &i; }(); }
#endif

// RUN: %goc-clang -std=c++20 -fno-exceptions -fno-rtti -fsyntax-only -Werror=return-stack-address %s
// RUN: not %goc-clang -std=c++20 -fno-exceptions -fno-rtti -fsyntax-only -Wno-return-stack-address -DBAD %s 2>&1 | FileCheck --check-prefix=BAD %s
// BAD: :19:{{.*}} error: goc: sptr escape
// BAD: :30:{{.*}} error: goc: sptr escape
// BAD: :32:{{.*}} error: goc: sptr escape
// BAD: 3 errors generated.
