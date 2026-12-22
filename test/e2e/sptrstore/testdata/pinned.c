// Not part of the program: run.sh compiles it for its error message.
#include "goc.h"

struct holder {
  gptr(int) g;
};

extern void ext(void *);

void keep(gptr(int) g) {
  // line 12 below is what the error must point at
  struct holder h;
  h.g = g;
  ext(&h);
}
