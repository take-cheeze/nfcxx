// reduction(original(private), ...): each thread has an original of its own.
#include <omp.h>
#include <cstdio>
struct V {
  double x, y;
  V(double a = 0, double b = 0) : x(a), y(b) {}
  V &operator+=(const V &o) { x += o.x; y += o.y; return *this; }
};
struct P { int v; };
#pragma omp declare reduction(+ : V : omp_out += omp_in) initializer(omp_priv = V())
#pragma omp declare reduction(mul : P : omp_out.v *= omp_in.v) initializer(omp_priv = P{1})
template<class T> static T tsum(int n)
{
  T all = 0;
#pragma omp parallel num_threads(3) reduction(+ : all)
  {
    T s = 1;
#pragma omp for reduction(original(private), + : s) schedule(dynamic)
    for (int i = 0; i < n; i++) s += T(i);
    all += s;
  }
  return all;
}
int main()
{
  int bad = 0;
#pragma omp parallel num_threads(4) reduction(+ : bad)
  {
    int id = omp_get_thread_num(), s = id * 100, m = id, a[4] = { id, 0, 1, 2 };
    double d = 2;
    V v(id, 1);
    P p = { id + 1 };
    int &r = s;
#pragma omp for reduction(default, original(private), + : s, a) reduction(original(private), max : m) reduction(original(private), * : d) nowait(0)
    for (int i = 0; i < 10; i++) { s += i; a[i % 4] += i; if (i * 3 > m) m = i * 3; if (i < 5) d *= 2; }
    if (s != id * 100 + 45 || a[0] != id + 12 || a[1] != 15 || a[2] != 9 || a[3] != 12 || m != 27 || d != 64) bad++;
#pragma omp for schedule(static, 1) reduction(for, original(private), + : v, a[1:2]) reduction(original(private), mul : p)
    for (int i = 0; i < 6; i++) { v += V(i, 1); a[1 + i % 2]++; p.v *= i + 1; }
    if (v.x != id + 15 || v.y != 7 || a[1] != 18 || a[2] != 12 || p.v != 720 * (id + 1)) bad += 10;
#pragma omp sections reduction(original(private), + : r)
    {
#pragma omp section
      r += 5;
#pragma omp section
      r += 6;
    }
#pragma omp scope reduction(original(private), + : s)
    s += 1;
#pragma omp for simd reduction(original(private), + : s)
    for (int i = 0; i < 100; i++) s++;
    if (s != id * 100 + 45 + 11 + 4 + 100) bad += 100;
  }
  int one = 3;
#pragma omp for reduction(original(private), + : one)
  for (int i = 0; i < 4; i++) one += i;
#pragma omp parallel for reduction(original(private), + : one)
  for (int i = 0; i < 4; i++) one += i;
  std::printf("%d %d %d %g\n", bad, one, tsum<int>(5), tsum<double>(4));
}
