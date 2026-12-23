int g();
extern "C" int f() {
  try {
    return g();
  } catch (...) {
    return 1;
  }
}
