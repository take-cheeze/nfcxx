// GCC's integer _Complex types in C++: overloads, templates, literals, new; cintcxx.out is what g++ prints
#include <cstdio>
template <class T> struct N; template <class T> const char *nm(T) { return __PRETTY_FUNCTION__; }
int f(_Complex int) { return 1; } int f(_Complex double) { return 2; } int f(int) { return 3; } int g(_Complex long, _Complex unsigned char, _Complex char) { return 4; }
int h(_Complex short*, _Complex short, _Complex unsigned, _Complex unsigned long long, _Complex long long, _Complex signed char, _Complex unsigned short, _Complex unsigned long) { return 5; }
template <class T> T sum(T a, T b) { a += b; return a * b; }
_Complex int dyn(int n) { return n + 1i; } _Complex int gd = dyn(4) * 2i;
constexpr _Complex int c1 = 3 + 4i; const _Complex int c2 = c1 * 2;
struct Q { _Complex int z = 2 + 1i; _Complex int get() const { return z * z; } };
int hex() { return __imag 0x1i + __imag 0i; }
int main() {
  printf("%d %d %d %d\n", f(1i), f(1.0i), f(1), g(1, 2i, 3)); auto r = sum(1 + 2i, 3 + 4i); printf("%d %d\n", __real r, __imag r);
  auto v = sum<_Complex unsigned char>(200 + 2i, 100i); printf("%d %d %zu\n", __real v, __imag v, sizeof v);
  printf("%d %d %d %d %d %d\n", __real gd, __imag gd, __real c1, __imag c2, __real Q().get(), __imag Q().get());
  auto l = [r](_Complex int q) { return q - r; }; auto m = l(1); printf("%d %d %d\n", __real m, __imag m, (int)(m == l(1)));
  _Complex int b{5, 6}; _Complex int e = {7}; _Complex int n{}; printf("%d %d %d %d\n", __real b, __imag b, __real e, __real n + __imag n);
  _Complex int *p = new _Complex int(3i); p[0] += 1; printf("%d %d\n", __real *p, __imag *p); delete p; bool t = b != 0; printf("%d\n", t);
}
// no narrowing between complex types
struct NC { _Complex signed char k; }; _Complex int nv; NC n1 = {-3 - 2i}, n2 = {nv}; _Complex double ng; struct NF { _Complex float x; } n3 = {ng}; struct NI { _Complex int x; } n4 = {ng};
