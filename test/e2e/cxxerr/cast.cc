struct A { virtual ~A(); };
struct B : A {};
extern "C" B *f(A *a) { return dynamic_cast<B *>(a); }
