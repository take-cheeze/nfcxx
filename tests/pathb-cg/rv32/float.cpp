#include <cstdio>
#include <cstdarg>
#include <cmath>
struct F1 { float a; }; struct F2 { float a, b; }; struct D2 { double a, b; }; struct FI { float a; int b; }; struct ID { int a; double b; }; struct BIG { double a, b, c; };
__attribute__((noinline)) double many(double a, double b, double c, double d, double e, double f, double g, double h, double i, float j, double k, int l) { return a + 2*b + 3*c + 4*d + 5*e + 6*f + 7*g + 8*h + 9*i + 10*j + 11*k + 12*l; }
__attribute__((noinline)) float manyf(float a, float b, float c, float d, float e, float f, float g, float h, float i, float j) { return a - b + c - d + e - f + g - h + i*3 - j*5; }
__attribute__((noinline)) double var(int n, ...) { va_list ap; va_start(ap, n); double s = 0; for (int k = 0; k < n; k++) { if (k & 1) s += va_arg(ap, int); s += va_arg(ap, double) * (k + 1); } va_end(ap); return s; }
__attribute__((noinline)) F1 f1(F1 x) { return {x.a * 2}; }
__attribute__((noinline)) F2 f2(F2 x, F2 y) { return {x.a + y.b, x.b - y.a}; }
__attribute__((noinline)) D2 d2(D2 x, D2 y, D2 z, D2 w, D2 v) { return {x.a + y.a + z.a + w.a + v.a, x.b + y.b + z.b + w.b + v.b * 3}; }
__attribute__((noinline)) FI fi(FI x, ID y) { return {x.a + (float)y.b, x.b + y.a}; }
__attribute__((noinline)) ID idm(double a, double b, double c, double d, double e, double f, double g, ID y, D2 z, float w) { return {y.a + (int)(a+b+c+d+e+f+g), y.b + z.a + z.b + w}; }
__attribute__((noinline)) BIG big(BIG x, double k) { return {x.a * k, x.b * k, x.c * k}; }
__attribute__((noinline)) double loop(double *a, float *b, int n) { double s = 0, p = 1; float t = 0; for (int i = 0; i < n; i++) { double u = a[i], v = u * u, w = sqrt(v + i); s += w; p *= 1 + u / 100; t += b[i] * 0.5f; if (s > 10) s -= 3.5; } return s + p * 1000 + t; }
double gd = 2.5; float gf = 1.25f;
int main(int argc, char **) {
  double z = argc - 1; float zf = z;
  printf("%.6f %.6f\n", many(1,2,3,4,5,6,7,8,9,10,11,12), manyf(1,2,3,4,5,6,7,8,9,10));
  printf("%.6f\n", var(12, 1.5, 7, 2.5, 3.5, 4, 4.5, 5.5, 6, 6.5, 7.5, 8, 8.5, 9.5, 10, 10.5, 11.5, 12, 12.5));
  F2 r = f2({1, 2}, {3, 4}); D2 q = d2({1,2},{3,4},{5,6},{7,8},{9,10}); FI s = fi({1.5f, 2}, {3, 4.25}); ID t = idm(1,2,3,4,5,6,7,{8, 9.5},{10, 11},12); BIG u = big({1,2,3}, gd);
  printf("%g %g %g %g %g %g %d %d %g %g %g %g\n", f1({gf}).a, r.a, r.b, q.a, q.b, s.a, s.b, t.a, t.b, u.a, u.b, u.c);
  double (*fp)(double *, float *, int) = loop; double a[20]; float b[20]; for (int i = 0; i < 20; i++) a[i] = i * 0.75 - z, b[i] = i + zf;
  printf("%.9f\n", fp(a, b, 20));
  long long ll = 1234567890123LL + argc; unsigned long long ull = ~0ull - argc; double dl = ll; float fl = ull; unsigned un = 3000000000u + argc; double du = un; float fu = un;
  printf("%.1f %.1f %lld %llu %u %d %.1f %.1f\n", dl, fl, (long long)(dl * 1.5), (unsigned long long)(gd * 1e12), (unsigned)du, (int)-gd, du, fu);
  union { double d; unsigned long long l; unsigned w[2]; } v; v.d = gd + argc; union { float f; unsigned w; } x; x.f = gf * argc;
  unsigned long long bits = __builtin_bit_cast(unsigned long long, gd * argc); double back = __builtin_bit_cast(double, bits + argc - 1);
  printf("%llx %x %llx %g %d %d %g %g %d\n", v.l, x.w, bits, back, gd < argc, gf == 1.25f, -gd * argc, fabs(z - gd), std::isnan(z / z));
}
