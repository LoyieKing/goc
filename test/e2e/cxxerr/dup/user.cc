// Weak here, and strong in two packages: goc cannot choose.
__attribute__((weak)) int twice(int x) { return 0; }
extern "C" int run() { return twice(3); }
