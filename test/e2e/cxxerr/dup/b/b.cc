int twice(int x) { return x + x; }
extern "C" int b_run() { return twice(2); }
