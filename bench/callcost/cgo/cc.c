#include "../clib/callcost.c"
#include "_cgo_export.h"

/* C → Go through the cgo export. */
int64_t cc_loop_go_int2(int64_t n) {
  int64_t s = 0;
  for (int64_t i = 0; i < n; i++)
    s = GoCbInt2(s, 1);
  return s;
}
