// complex arithmetic has gcc's results: infinities, NaNs, signed zeros, and operations with one real operand (run.sh)
#include <cmath>
#include <complex>
#include <cstdio>

static void put(const char *what, long double re, long double im) {
  // the sign of a NaN is not compared
  if (std::isnan(re)) re = std::fabs(re);
  if (std::isnan(im)) im = std::fabs(im);
  std::printf("%s %Lg %Lg\n", what, re, im);
}

template <class T> struct ops {
  typedef _Complex float cf;
  typedef std::complex<T> C;
  __attribute__((noinline)) static void both(C a, C b) {
    C x = a * b, y = a / b;
    put("mul", x.real(), x.imag());
    put("div", y.real(), y.imag());
    C p = a, q = a;
    p *= b;
    q /= b;
    put("mul=", p.real(), p.imag());
    put("div=", q.real(), q.imag());
  }
  __attribute__((noinline)) static void real(C a, T r) {
    C x = a * r, y = r * a, z = a / r, w = r / a;
    put("c*r", x.real(), x.imag());
    put("r*c", y.real(), y.imag());
    put("c/r", z.real(), z.imag());
    put("r/c", w.real(), w.imag());
    C s = a + r, t = r + a, u = a - r, v = r - a;
    put("c+r", s.real(), s.imag());
    put("r+c", t.real(), t.imag());
    put("c-r", u.real(), u.imag());
    put("r-c", v.real(), v.imag());
    C p = a, q = a, m = a, n = a;
    p *= r;
    q /= r;
    m += r;
    n -= r;
    put("*=r", p.real(), p.imag());
    put("/=r", q.real(), q.imag());
    put("+=r", m.real(), m.imag());
    put("-=r", n.real(), n.imag());
    // an explicit conversion of the real operand stays a complex operation
    C e = a * C(r), f = C(r) * a, g = a / C(r);
    put("c*C(r)", e.real(), e.imag());
    put("C(r)*c", f.real(), f.imag());
    put("c/C(r)", g.real(), g.imag());
  }
  static void all(const char *name) {
    const T v[] = {0, static_cast<T>(-0.0), 1, -2, static_cast<T>(INFINITY), static_cast<T>(-INFINITY), static_cast<T>(NAN)};
    std::printf("%s\n", name);
    for (T a : v)
      for (T b : v) {
        for (T c : v) {
          real(C(a, b), c);
          for (T d : v) both(C(a, b), C(c, d));
        }
      }
  }
};

// the GNU operators, with constants and an integer operand
__attribute__((noinline)) static void gnu(__complex__ double z, double r, int i) {
  __complex__ double a = z * 2.0, b = 2.0 * z, c = z / 2.0, d = z * i, e = z + 1.0, f = 1.0 - z, g = z * (__complex__ double)2.0;
  __complex__ float h = (__complex__ float)z, k = h * (float)r;
  put("z*2.0", __real__ a, __imag__ a);
  put("2.0*z", __real__ b, __imag__ b);
  put("z/2.0", __real__ c, __imag__ c);
  put("z*int", __real__ d, __imag__ d);
  put("z+1.0", __real__ e, __imag__ e);
  put("1.0-z", __real__ f, __imag__ f);
  put("z*(complex)2.0", __real__ g, __imag__ g);
  put("cf*float", __real__ k, __imag__ k);
}

int main() {
  ops<float>::all("float");
  ops<double>::all("double");
  ops<long double>::all("long double");
  const double v[] = {0, -0.0, 1, -2, INFINITY, -INFINITY, NAN};
  for (double a : v)
    for (double b : v) {
      __complex__ double z;
      __real__ z = a;
      __imag__ z = b;
      gnu(z, b, 3);
    }
}
