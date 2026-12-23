#include "init.h"

// The files of a package in the order of their names, and a file's objects
// in the order of their definition, within one priority.
static Noted a(20), b(21);
__attribute__((init_priority(300))) static Noted early(12);
__attribute__((init_priority(200))) static Noted earlier(11);

// A constructor on a goroutine stack: recursion grows it, and Go code runs.
struct Deep {
  long sum = 0;
  Deep *self = this;
  Deep() {
    sum = down(4000);
    init_go(sum);
    note(self == this ? 22 : -1);
  }
  static __attribute__((noinline)) long down(long n) {
    volatile long pad[16];
    pad[n & 15] = n;
    return n ? down(n - 1) + pad[n & 15] : 0;
  }
};
static Deep deep;

// An array, and an object used by a later file's constructor.
Table table[3] = {Table(1), Table(2), Table(3)};
extern "C" long init_deep() { return deep.sum; }

// Runs at exit in a C program; never in a Go one.
struct Loud {
  ~Loud() { note(-100); }
};
static Loud loud;
__attribute__((destructor)) static void atEnd() { note(-101); }
