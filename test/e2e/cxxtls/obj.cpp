#include "tls.h"
thread_local Obj shared;
Obj::Obj() : id(__atomic_add_fetch(&made, 1, __ATOMIC_RELAXED)) {}
Obj::~Obj() {
  if (self == this && pad[5] == 6)
    __atomic_add_fetch(&gone, 1, __ATOMIC_RELAXED);
}
