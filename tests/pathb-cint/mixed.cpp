// `complex op= x` with other types on the right, floating ones too; mixed.out is what g++ prints
#include <cstdio>
template <class A, class B> __attribute__((noinline)) A f(A a, B b) { A p = a, q = a, r = a, s = a; p += b; q -= b; r *= b; s /= b; return p + q * r - s; }
#define P(e) { auto v = e; printf("%-60s %zu %.5g %.5g\n", #e, sizeof v, (double)__real__ v, (double)__imag__ v); }
int main() {
  _Complex float cf = 1.5f + 2.0if; _Complex double cd = -3.25 + 0.5i; _Complex long double cl = 4.0L - 1.0il; _Complex int ci = 7 - 3i; _Complex unsigned char cu = 9 + 200i;
  float x = 2.5f; double d = -1.25; int i = 3; long double l = 0.5L; unsigned u = 5;
#define R(a) P(f(a, cf)) P(f(a, cd)) P(f(a, cl)) P(f(a, ci)) P(f(a, cu)) P(f(a, x)) P(f(a, d)) P(f(a, i)) P(f(a, l)) P(f(a, u))
  R(cf) R(cd) R(cl) R(ci)
  cu = 9 + 20i; P(f(cu, ci)) P(f(cu, cu)) P(f(cu, i)) P(f(cu, u)) { _Complex unsigned char w = cu; w += cd; P(w) w *= x; P(w) w -= cl; P(w) }
  bool b = cd != 0; printf("%d %d %d\n", b, (bool)ci, !cu); cf++; ++cd; --ci; P(cf) P(cd) P(ci)
}
