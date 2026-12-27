// The names of functions whose template arguments are class values, and of names outside ASCII; names.txt is what gcc 16 gives.
#include <cstddef>
template<size_t N> struct fs { char v[N]{}; constexpr fs(const char (&s)[N]) { for (size_t i = 0; i < N; i++) v[i] = s[i]; } };
template<fs s> void a1() {} template void a1<"abc">(); template void a1<"">(); template void a1<"a\0b\0">();
struct Q { int a, b; }; struct D { int a = 0, b = 0; }; struct C { int a, b; constexpr C(int x, int y) : a(x), b(y) {} };
template<Q q> void a2() {} template void a2<Q{3, 0}>(); template void a2<Q{0, 0}>(); template void a2<Q{0, 1}>();
template<D q> void a3() {} template void a3<D{3, 0}>(); template void a3<D{}>();
template<C q> void a4() {} template void a4<C{3, 0}>(); template void a4<C{0, 0}>();
struct N1 { Q q; int *p; bool b; double d; float f[2]; }; int gv;
template<N1 q> void a5() {} template void a5<N1{{1, 0}, nullptr, false, 0.0, {0, 0}}>(); template void a5<N1{{0, 0}, &gv, false, 0.0, {0, 0}}>(); template void a5<N1{{0, 0}, nullptr, true, -0.0, {0, 1}}>();
struct N2 { C c; int z; }; template<N2 q> void a6() {} template void a6<N2{{0, 0}, 0}>(); template void a6<N2{{1, 0}, 0}>();
struct B { int x; }; struct E1 : B { int y; }; template<E1 q> void a7() {} template void a7<E1{{0}, 0}>(); template void a7<E1{{2}, 0}>();
enum class en { z, o }; struct N3 { en e; int B::*pm; void (*f)(); }; template<N3 q> void a8() {} template void a8<N3{en::o, nullptr, nullptr}>(); template void a8<N3{en::z, &B::x, nullptr}>();
union U { int i; float f; }; struct N4 { U u; int k; }; template<N4 q> void a9() {} template void a9<N4{{.f = 1.0f}, 0}>(); template void a9<N4{{.i = 0}, 0}>(); template void a9<N4{{.i = 5}, 1}>();
struct N5 { wchar_t w[3]; char8_t u[2]; unsigned char uc[3]; signed char sc[2]; }; template<N5 q> void b1() {} template void b1<N5{{L'a'}, {u8'b'}, {1, 2, 0}, {-1}}>();
struct N6 { char c[2][3]; const char k[3]; }; template<N6 q> void b2() {} template void b2<N6{{{'a'}, {}}, {'b'}}>(); template void b2<N6{{{}, {'a'}}, {}}>();
struct Em {}; struct N7 { Em e; int a; Em g; }; template<N7 q> void b3() {} template void b3<N7{{}, 0, {}}>(); template void b3<N7{{}, 1, {}}>(); template<Em q> void b4() {} template void b4<Em{}>();
template<auto x> void b5() {} template void b5<Q{1, 0}>(); template void b5<C{1, 0}>();
struct größe { int f(größe *); static int zähl; };
int größe::f(größe *) { return zähl; }
int größe::zähl = 3;
namespace é { template<class T> T ñ(T t) { return t; } }
int größei(int a) { return é::ñ(a); }
extern "C" int größec(int a) { return a; }
int größevar;
