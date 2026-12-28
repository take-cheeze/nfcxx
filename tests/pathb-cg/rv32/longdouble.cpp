#include <cstdio>
#include <cstdarg>
#include <limits>
struct V { long double a, b; int c; };
static V gv = {3.14159265358979323846264338327950288L, -0.5L, 3};
static long double garr[3] = {1e300L, 3.0L, -7.25L};
struct B { virtual long double f(long double x) { return x * 2; } };
struct D : B { long double f(long double x) override { return x * 3; } };
template <class T> T tw(T x) { return x + x; }
V mk(long double x) { return {x, x * x, 1}; }
int main(int argc, char **) {
  B *p = argc ? (B *)new D : new B;
  long double x = p->f(argc), y = tw(x);
  V v = mk(y);
  unsigned long long u = 0xfedcba9876543210ull; long long s = -123456789012345ll;
  long double lu = u, ls = s;
  float fl = (float)x; double db = (double)y; long double back = (long double)fl + db;
  long double acc = 0; for (long double &e : garr) acc += e > 1e100L ? 1 : e;
  unsigned short us = (unsigned short)(y * 100); signed char sc = (signed char)-y; bool bo = x;
  auto lam = [=](long double k) -> long double { return k * gv.a - gv.b + gv.c; };
  long double z = lam(x); z += 2; z -= 1.5; z *= argc; z /= 3; z = -z; z++; --z;
  int i = 5; i += z; double d2 = z; d2 += 1.0L;
  printf("%d %d %d\n", (int)x, (int)y, (int)v.b);
  printf("%llu %lld\n", (unsigned long long)lu, (long long)ls);
  printf("%d %d %d %d %d %d\n", (int)(back * 10), (int)(acc * 4), us, sc, bo, (int)(z * 1000000));
  printf("%d %d %d %d\n", i, (int)(d2 * 1000), x == 3.0L, x < y && !(x >= y) && x != y);
  printf("%d %d\n", std::numeric_limits<long double>::digits, (int)(std::numeric_limits<long double>::epsilon() * 1e34L));
}
