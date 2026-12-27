#include <stdarg.h>
typedef _Float16 h;
struct alignas(8) A { float x; };
struct alignas(16) B { float x, y, z; };
struct C6 { alignas(8) float x; int y; };
struct D { float x; alignas(8) double y; };
struct alignas(16) E { double x; };
struct alignas(16) F { long x; };
struct H1 { h a; }; struct H2 { h a, b; }; struct H3 { h a, b, c; }; struct H4 { h a, b, c, d; }; struct H5 { h a, b, c, d, e; };
struct H6 { float x; h a; }; struct H7 { h a; int b; }; struct H8 { h a; short b; }; struct H9 { double d; h a; };
union U1 { h a; }; union U2 { h a; int i; }; union U3 { h a; float f; }; struct H10 { h a; long l; h b; };
#define ALL(X) X(A) X(B) X(C6) X(D) X(E) X(F) X(H1) X(H2) X(H3) X(H4) X(H5) X(H6) X(H7) X(H8) X(H9) X(U1) X(U2) X(U3) X(H10)
#define DECL(T) T id_##T(int a, T t, long b, double c, int *ok); T va_##T(int n, ...);
ALL(DECL)
struct alignas(16) M { long a, b, c, d; };
M va_M(int n, ...); int vs(int n, ...);
