#include "shared.h"

extern "C" void *lib_shared() { return &sharedVar; }
extern "C" long lib_bump() { return bumpShared(); }

Shape *makeScaled(long v) { return new Scaled<100>(v); }
