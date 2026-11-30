// Layout dump test (tests/layout/run.sh): the classes whose layout the dump prints. With -DLAYOUT_CHECK the program prints
// the offsets and sizes that the host compiler computes (offsetof, sizeof, alignof), which the test compares with the dump.
#include <cstddef>
#include <cstdio>

struct X { char m1; int m2; virtual void f(); virtual ~X(); };
struct Base { int b; };
struct D : Base { double d; unsigned bf : 3; long l; };
struct V : virtual Base { short s; };
struct E {};
struct U { int i; char c[5]; };
struct Pad { char a; double b; char c; };
struct Mixed { short s; char c; long long ll; };

#ifdef LAYOUT_CHECK
#define OFF(T, m) std::printf("%s.%s %zu\n", #T, #m, offsetof(T, m))
#define SZ(T) std::printf("%s sizeof %zu align %zu\n", #T, sizeof(T), alignof(T))
int main() {
  SZ(X); OFF(X, m1); OFF(X, m2);
  SZ(Base); OFF(Base, b);
  SZ(D); OFF(D, d); OFF(D, l);
  SZ(V); OFF(V, s);
  SZ(E);
  SZ(U); OFF(U, i); OFF(U, c);
  SZ(Pad); OFF(Pad, a); OFF(Pad, b); OFF(Pad, c);
  SZ(Mixed); OFF(Mixed, s); OFF(Mixed, c); OFF(Mixed, ll);
}
#else
void X::f() {}
X::~X() {}
int main() { X x; D d; V v; E e; U u; Pad p; Mixed m; (void)x; (void)d; (void)v; (void)e; (void)u; (void)p; (void)m; return 0; }
#endif
