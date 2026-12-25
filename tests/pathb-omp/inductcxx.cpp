// The clause induction in C++: classes, references, members, templates, inductions of the program's in namespaces, classes and blocks.
#include <cstdio>
#include <vector>
#include <atomic>
struct Point {
  double x, y;
  Point(double a, double b) : x(a), y(b) { live++; }
  Point(const Point &o) : x(o.x), y(o.y) { live++; }
  Point &operator=(const Point &o) = default;
  ~Point() { live--; }
  Point next(double d) const { return Point(x + d, y + 2 * d); }
  static std::atomic<int> live;
};
std::atomic<int> Point::live;
#pragma omp declare induction(along : (Point, double)) inductor(omp_var = omp_var.next(omp_step)) collector(omp_step * omp_idx)
#pragma omp declare induction(+ : (Point, float)) inductor(omp_var = omp_var.next(omp_step)) collector(omp_step * omp_idx)
struct Pixel : Point { Pixel(double a, double b) : Point(a, b) {} Pixel &operator=(const Point &p) { Point::operator=(p); return *this; } };
namespace geo {
struct Angle { int deg; };
#pragma omp declare induction(rotate : (Angle, int)) inductor(omp_var.deg = (omp_var.deg + omp_step) % 360) collector((int)(omp_step * omp_idx % 360))
}
template <class T> struct Sum {
  T v;
#pragma omp declare induction(twice : T) inductor(omp_var += 2 * omp_step) collector(omp_step * omp_idx)
  T member(int n, T by) {
    T total = 0;
#pragma omp parallel for induction(step(by), twice : v) reduction(+ : total) schedule(dynamic, 2)
    for (int i = 0; i < n; i++) { total += v; v += 2 * by; }
    return total;
  }
};
static double value(const Point &p, int i) { return p.y * i; }
static double value(double d, int i) { return d * i; }
static Point advance(const Point &p, float by) { return p.next(by); }
static double advance(double d, double by) { return d + by; }
template <class T, class S> static T run(T x, S by, int n, double &sum) {
#pragma omp parallel for induction(step(by), + : x) reduction(+ : sum) schedule(static, 1) num_threads(3)
  for (int i = 0; i < n; i++) { sum += value(x, i); x = advance(x, by); }
  return x;
}
int main() {
  {
    Point p(1, 2);
    double sum = 0;
#pragma omp parallel for induction(step(0.25), along : p) reduction(+ : sum) schedule(dynamic, 3)
    for (int i = 0; i < 50; i++) { sum += p.x * p.y; p = p.next(0.25); }
    double want = 0; Point q(1, 2);
    for (int i = 0; i < 50; i++) { want += q.x * q.y; q = q.next(0.25); }
    printf("%g %g %d\n", p.x, p.y, sum == want);
    Pixel x(0, 0);
    int bad = 0;
#pragma omp parallel for induction(along, step(1.0) : x) reduction(+ : bad) schedule(static, 2)
    for (int i = 0; i < 20; i++) { bad += x.x != i; x = x.next(1); }
    printf("%g %d\n", x.y, bad);
    geo::Angle a{350};
    long deg = 0;
#pragma omp parallel for induction(step(15), geo::rotate : a) reduction(+ : deg)
    for (int i = 0; i < 30; i++) { deg += a.deg; a.deg = (a.deg + 15) % 360; }
#pragma omp parallel for induction(step(15), rotate : a) reduction(+ : deg)
    for (int i = 0; i < 30; i++) { deg += a.deg; a.deg = (a.deg + 15) % 360; }
    printf("%d %ld\n", a.deg, deg);
    double s1 = 0, s2 = 0;
    Point r = run(Point(1, 1), 0.5f, 12, s1);
    double d = run(2.0, 0.5, 12, s2);
    printf("%g %g %g %g\n", r.y, s1, d, s2);
  }
  printf("%d\n", (int)Point::live);
  Sum<int> si{1};
  Sum<double> sd{1};
  int ti = si.member(10, 3);
  double td = sd.member(10, 0.5);
  printf("%d %d %g %g\n", ti, si.v, td, sd.v);
  int base = 3, &x = base, sum = 0;
  std::vector<int> v(17, 2);
#pragma omp parallel for induction(step(3), * : x) reduction(+ : sum) schedule(static, 4)
  for (int &e : v) { e = x; sum += x & 7; x = (int)(3u * x); }
  printf("%d %d %d\n", v[0], v[9], sum);
  int inside = [&] {
#pragma omp declare induction(minus : int) inductor(omp_var -= omp_step) collector(omp_step * omp_idx)
    int y = 100;
#pragma omp parallel for induction(step(2), minus : y) schedule(dynamic)
    for (int i = 0; i < 25; i++) { v[i % 17] = y; y -= 2; }
    return y;
  }();
  printf("%d\n", inside);
}
