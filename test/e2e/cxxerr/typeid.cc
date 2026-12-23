namespace std {
class type_info;
}
struct S { virtual ~S(); };
extern "C" const void *f(S *s) { return &typeid(*s); }
