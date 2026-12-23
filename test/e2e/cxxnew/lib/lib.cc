#include "../new.h"
extern "C" long *lib_new() { return new long(5); }
extern "C" long *lib_new_nothrow() { return new (std::nothrow) long(6); }
extern "C" void lib_delete(long *p) { delete p; }
