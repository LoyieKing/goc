#include "../tls.h"
thread_local long plainShared = 77;
extern "C" void *lib_inline_addr() { return &inlineTls; }
