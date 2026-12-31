// Every algorithm of lib/stdpar against its sequential result, on heap, stack and vector memory. Prints "stdpar algo: 0 wrong".
#include <algorithm>
#include <cmath>
#include <cfenv>
#include <cstdio>
#include <cstdlib>
#include <execution>
#include <memory>
#include <numeric>
#include <vector>

struct Vec3 { double x, y, z; };
struct Add3 { Vec3 operator()(const Vec3 &a, const Vec3 &b) const { return {a.x + b.x, a.y + b.y, a.z + b.z}; } };
static const int table[8] = {3, 1, 4, 1};   // zeros at the end, and only the loop names it
static int wrong = 0;
int shadowed = 7;   // a mutable global no loop names: a local of the same name is not it
#define CHECK(c) do { if (!(c)) wrong++, std::printf("wrong: line %d\n", __LINE__); } while (0)

template <class T> void scale(T *p, std::size_t n, T a) {   // a lambda in a function template: an instance per T
  std::for_each(std::execution::par_unseq, p, p + n, [a](T &v) { v *= a; });
}

int main() {
  feenableexcept(FE_DIVBYZERO | FE_INVALID | FE_OVERFLOW);   // as a solver does: loading the kernels must not trap
  const auto par = std::execution::par_unseq;
  const std::size_t n = 100003;
  std::vector<double> x(n), y(n), z(n);
  for (std::size_t i = 0; i < n; i++) x[i] = (double)(i % 1000), y[i] = (double)(i % 7);
  double *xp = x.data(), *zp = z.data();

  std::transform(par, x.begin(), x.end(), y.begin(), z.begin(), [](double a, double b) { return 2 * a + b; });
  for (std::size_t i = 0; i < n; i++) if (z[i] != 2 * x[i] + y[i]) { CHECK(!"binary transform"); break; }
  std::transform(par, x.begin(), x.end(), z.begin(), [](double a) { return std::sqrt(a) + std::fabs(-a); });
  for (std::size_t i = 0; i < n; i++) if (std::fabs(z[i] - (std::sqrt(x[i]) + x[i])) > 1e-12) { CHECK(!"unary transform"); break; }
  std::fill(par, z.begin(), z.end(), 3.5);
  CHECK(z.front() == 3.5 && z.back() == 3.5 && std::count(z.begin(), z.end(), 3.5) == (long)n);
  CHECK(std::fill_n(par, z.begin(), 10, 1.0) == z.begin() + 10 && z[9] == 1.0 && z[10] == 3.5);
  CHECK(std::copy(par, x.begin(), x.end(), z.begin()) == z.end() && z == x);
  CHECK(std::for_each_n(par, zp, n, [](double &v) { v += 1; }) == zp + n && z[n - 1] == x[n - 1] + 1);
  scale(zp, n, 2.0);
  CHECK(z[5] == 2 * (x[5] + 1));
  std::vector<float> f(2000, 1.5f);
  scale(f.data(), f.size(), 4.0f);
  CHECK(f[1999] == 6.0f);

  long long want = 0;
  double dot = 0;
  for (std::size_t i = 0; i < n; i++) want += (long long)x[i], dot += x[i] * y[i];
  CHECK(std::reduce(par, x.begin(), x.end()) == (double)want);
  CHECK(std::reduce(par, x.begin(), x.end(), 5.0) == (double)want + 5);
  CHECK(std::reduce(par, x.begin(), x.end(), -1.0, [](double a, double b) { return a > b ? a : b; }) == 999);
  CHECK(std::transform_reduce(par, x.begin(), x.end(), y.begin(), 0.0) == dot);
  CHECK(std::transform_reduce(par, x.begin(), x.end(), 0.0, std::plus<>(), [xp](double v) { return v - xp[0]; }) == (double)want);
  CHECK(std::reduce(par, x.begin(), x.begin() + 3) == 3);
  CHECK(std::reduce(par, x.begin(), x.begin(), 7.0) == 7);

  std::vector<Vec3> v(5000, Vec3{1, 2, 3});
  const Vec3 s = std::reduce(par, v.begin(), v.end(), Vec3{0, 0, 0}, Add3{});
  CHECK(s.x == 5000 && s.y == 10000 && s.z == 15000);

  double local[2048] = {};   // a stack array, reached through a pointer in the closure
  double *lp = local;
  const double *yp = y.data();
  std::for_each_n(par, local, 2048, [lp, yp](double &e) { e = yp[&e - lp] + 1; });
  CHECK(local[13] == y[13] + 1 && local[2047] == y[2047] + 1);

  std::vector<int> t(1000);   // a constant table of the program, read by the loop
  int *tp = t.data();
  std::for_each(par, t.begin(), t.end(), [tp](int &e) { e = table[(&e - tp) % 4]; });
  CHECK(t[2] == 4 && t[999] == 1);

  // the math the device has instructions for
  std::vector<double> m(4096);
  double *mp = m.data();
  std::for_each(par, m.begin(), m.end(), [mp](double &e) {
    const double v = 0.37 * (double)(&e - mp) - 500.25;
    e = std::floor(v) + 3 * std::ceil(v) + 5 * std::trunc(v) + 7 * std::rint(v) + std::fma(v, v, 1.0) +
        std::fmin(v, 2.0) + std::fmax(v, -2.0) + std::fabs(v) + std::sqrt(std::fabs(v));
  });
  for (std::size_t i = 0; i < m.size(); i++) {
    const double v = 0.37 * (double)i - 500.25;
    const double e = std::floor(v) + 3 * std::ceil(v) + 5 * std::trunc(v) + 7 * std::rint(v) + std::fma(v, v, 1.0) +
                     std::fmin(v, 2.0) + std::fmax(v, -2.0) + std::fabs(v) + std::sqrt(std::fabs(v));
    if (std::fabs(m[i] - e) > 1e-9) { CHECK(!"math"); break; }
  }

  // large allocations are managed memory, small ones are not, and both free: reused blocks, over-aligned types, many sizes
  struct alignas(64) Wide { double d[8]; };
  for (int round = 0; round < 3; round++)
    for (std::size_t m : {10u, 8192u, 100000u, 300000u}) {
      std::vector<double> a(m, 1.0);
      std::vector<Wide> w(m / 8 + 1);
      double *ap = a.data();
      std::for_each(par, a.begin(), a.end(), [ap](double &e) { e += (double)(&e - ap); });
      CHECK(a[m - 1] == (double)m && std::reduce(par, a.begin(), a.end()) == (double)m * (double)(m + 1) / 2);
      CHECK(reinterpret_cast<std::size_t>(w.data()) % 64 == 0);
    }

  // function objects whose operator() is not const, as the standard allows (OpenFOAM's have it)
  struct Twice { double operator()(double v) { return 2 * v; } };
  struct Max { double operator()(double p, double q) { return p > q ? p : q; } };
  std::transform(par, x.begin(), x.end(), z.begin(), Twice{});
  CHECK(z[999] == 1998 && std::reduce(par, z.begin(), z.end(), 0.0, Max{}) == 1998);

  // the qualifiers nvc++ takes in ordinary C++
  std::transform(par, x.begin(), x.end(), z.begin(), [] __host__ __device__(double v) { return v + 1; });
  CHECK(z[999] == 1000);

  std::transform(par, x.begin(), x.end(), z.begin(), [](double v) {
    double shadowed = v * 2;
    return shadowed + 1;
  });
  CHECK(z[999] == 1999 && shadowed == 7);

  // a policy passed by value, as a generic lambda gets it: a non-const lvalue, and a temporary
  auto by_value = [&](auto policy) {
    std::fill(policy, z.begin(), z.end(), 1.0);
    std::copy(policy, x.begin(), x.end(), z.begin());
    return std::transform_reduce(policy, z.begin(), z.end(), 0.0, std::plus<>(), [](double v) { return v; });
  };
  double sum = 0;
  for (double v : x) sum += v;
  CHECK(by_value(std::execution::par_unseq) == sum);
  auto temporary = std::execution::par_unseq;
  CHECK(std::reduce(std::move(temporary), z.begin(), z.end()) == sum);

  std::vector<long> neg(1000, -3);
  std::for_each(par, neg.begin(), neg.end(), [](long &v) { v = std::abs(v) + std::abs((int)v); });
  CHECK(neg[999] == 6 && fegetexcept() == (FE_DIVBYZERO | FE_INVALID | FE_OVERFLOW));

  // counts and searches: reductions over the indices
  {
    std::vector<int> q(n);
    for (std::size_t i = 0; i < n; i++) q[i] = (int)((i * 2654435761u) % 1000);
    CHECK(std::count(par, q.begin(), q.end(), 7) == std::count(q.begin(), q.end(), 7));
    CHECK(std::count_if(par, q.begin(), q.end(), [](int v) { return v % 3 == 0; }) == std::count_if(q.begin(), q.end(), [](int v) { return v % 3 == 0; }));
    CHECK(std::find(par, q.begin(), q.end(), 999) == std::find(q.begin(), q.end(), 999));
    CHECK(std::find(par, q.begin(), q.end(), -1) == q.end());
    CHECK(std::find_if(par, q.begin(), q.end(), [](int v) { return v > 990; }) == std::find_if(q.begin(), q.end(), [](int v) { return v > 990; }));
    CHECK(std::find_if_not(par, q.begin(), q.end(), [](int v) { return v < 990; }) == std::find_if(q.begin(), q.end(), [](int v) { return v >= 990; }));
    CHECK(std::all_of(par, q.begin(), q.end(), [](int v) { return v < 1000; }) && !std::all_of(par, q.begin(), q.end(), [](int v) { return v < 999; }));
    CHECK(std::any_of(par, q.begin(), q.end(), [](int v) { return v == 500; }) && !std::any_of(par, q.begin(), q.end(), [](int v) { return v < 0; }));
    CHECK(std::none_of(par, q.begin(), q.end(), [](int v) { return v < 0; }) && !std::none_of(par, q.begin(), q.end(), [](int v) { return v == 1; }));
    CHECK(std::min_element(par, q.begin(), q.end()) == std::min_element(q.begin(), q.end()));
    CHECK(std::max_element(par, q.begin(), q.end()) == std::max_element(q.begin(), q.end()));
    CHECK(std::max_element(par, q.begin(), q.end(), std::greater<>()) == std::max_element(q.begin(), q.end(), std::greater<>()));
    CHECK(std::min_element(par, q.begin(), q.begin()) == q.begin());
    std::vector<int> r(q);
    CHECK(std::equal(par, q.begin(), q.end(), r.begin()) && std::mismatch(par, q.begin(), q.end(), r.begin()).first == q.end());
    r[n - 5] += 1;
    CHECK(!std::equal(par, q.begin(), q.end(), r.begin()) && std::mismatch(par, q.begin(), q.end(), r.begin()).second == r.end() - 5);
    CHECK(std::is_sorted_until(par, q.begin(), q.end()) == std::is_sorted_until(q.begin(), q.end()) && !std::is_sorted(par, q.begin(), q.end()));

    // loops
    std::vector<int> want(q), got(q), out(n), out2(n);
    std::replace(want.begin(), want.end(), 7, -7);
    std::replace(par, got.begin(), got.end(), 7, -7);
    CHECK(got == want);
    std::replace_if(want.begin(), want.end(), [](int v) { return v > 900; }, 0);
    std::replace_if(par, got.begin(), got.end(), [](int v) { return v > 900; }, 0);
    CHECK(got == want);
    std::replace_copy(q.begin(), q.end(), out.begin(), 3, 33);
    CHECK(std::replace_copy(par, q.begin(), q.end(), out2.begin(), 3, 33) == out2.end() && out == out2);
    CHECK(std::copy_n(par, q.begin(), n - 1, out2.begin()) == out2.end() - 1 && std::equal(q.begin(), q.end() - 1, out2.begin()));
    std::reverse(want.begin(), want.end());
    std::reverse(par, got.begin(), got.end());
    CHECK(got == want);
    CHECK(std::reverse_copy(par, q.begin(), q.end(), out2.begin()) == out2.end() && out2[0] == q[n - 1] && out2[n - 1] == q[0]);
    CHECK(std::swap_ranges(par, got.begin(), got.end(), out2.begin()) == out2.end() && out2 == want && got[0] == q[n - 1]);
    std::adjacent_difference(q.begin(), q.end(), out.begin());
    CHECK(std::adjacent_difference(par, q.begin(), q.end(), out2.begin()) == out2.end() && out == out2);

    // scans, also in place and with a type of several words
    std::vector<long> ps(n), ps2(n);
    std::inclusive_scan(q.begin(), q.end(), ps.begin(), std::plus<>(), 0L);
    CHECK(std::inclusive_scan(par, q.begin(), q.end(), ps2.begin(), std::plus<>(), 0L) == ps2.end() && ps == ps2);
    std::inclusive_scan(q.begin(), q.end(), out.begin());
    std::inclusive_scan(par, q.begin(), q.end(), out2.begin());
    CHECK(out == out2);
    std::inclusive_scan(q.begin(), q.end(), out.begin(), [](int a, int b) { return a > b ? a : b; });
    std::inclusive_scan(par, q.begin(), q.end(), out2.begin(), [](int a, int b) { return a > b ? a : b; });
    CHECK(out == out2);
    std::exclusive_scan(q.begin(), q.end(), ps.begin(), 5L);
    std::exclusive_scan(par, q.begin(), q.end(), ps2.begin(), 5L);
    CHECK(ps == ps2);
    std::transform_exclusive_scan(q.begin(), q.end(), ps.begin(), 1L, std::plus<>(), [](int v) { return (long)v * v; });
    std::transform_exclusive_scan(par, q.begin(), q.end(), ps2.begin(), 1L, std::plus<>(), [](int v) { return (long)v * v; });
    CHECK(ps == ps2);
    std::transform_inclusive_scan(q.begin(), q.end(), ps.begin(), std::plus<>(), [](int v) { return (long)v + 1; });
    std::transform_inclusive_scan(par, q.begin(), q.end(), ps2.begin(), std::plus<>(), [](int v) { return (long)v + 1; });
    CHECK(ps == ps2);
    std::vector<int> in_place(q), in_place2(q);
    std::exclusive_scan(in_place.begin(), in_place.end(), in_place.begin(), 0);
    std::exclusive_scan(par, in_place2.begin(), in_place2.end(), in_place2.begin(), 0);
    CHECK(in_place == in_place2);
    std::inclusive_scan(par, q.begin(), q.begin() + 5, out2.begin());   // a short one
    CHECK(out2[4] == q[0] + q[1] + q[2] + q[3] + q[4]);
    std::vector<Vec3> pv(5000), pv2(5000);
    std::inclusive_scan(v.begin(), v.end(), pv.begin(), Add3{});
    std::inclusive_scan(par, v.begin(), v.end(), pv2.begin(), Add3{});
    CHECK(pv2[4999].x == 5000 && pv2[4999].z == 15000 && pv2[17].y == pv[17].y);

    // sorts: stable, with a comparison of the caller's, of sizes that are no multiple of anything
    struct Rec { int key; unsigned at; };
    for (std::size_t m : {std::size_t(5), std::size_t(4096), std::size_t(70001), n}) {
      std::vector<int> a(q.begin(), q.begin() + m), b(a);
      std::sort(a.begin(), a.end());
      std::sort(par, b.begin(), b.end());
      CHECK(a == b && std::is_sorted(par, b.begin(), b.end()));
      std::sort(par, b.begin(), b.end(), std::greater<>());
      CHECK(std::is_sorted(b.begin(), b.end(), std::greater<>()) && b[0] == a[m - 1]);
      std::vector<Rec> ra(m), rb;
      for (std::size_t i = 0; i < m; i++) ra[i] = Rec{q[i] % 50, (unsigned)i};
      rb = ra;
      const auto by_key = [](const Rec &l, const Rec &r) { return l.key < r.key; };
      std::stable_sort(ra.begin(), ra.end(), by_key);
      std::stable_sort(par, rb.begin(), rb.end(), by_key);
      bool same = true;
      for (std::size_t i = 0; i < m; i++) same = same && ra[i].key == rb[i].key && ra[i].at == rb[i].at;
      CHECK(same);
    }
    // the elements that are kept: copies, and in place
    {
      const auto odd = [](int v) { return v % 2 != 0; };
      std::vector<int> w(n), w2(n), y1(n), n1(n), y2(n), n2(n);
      auto e1 = std::copy_if(q.begin(), q.end(), w.begin(), odd);
      auto e2 = std::copy_if(par, q.begin(), q.end(), w2.begin(), odd);
      CHECK(e1 - w.begin() == e2 - w2.begin() && std::equal(w.begin(), e1, w2.begin()));
      e1 = std::remove_copy(q.begin(), q.end(), w.begin(), 7);
      e2 = std::remove_copy(par, q.begin(), q.end(), w2.begin(), 7);
      CHECK(e1 - w.begin() == e2 - w2.begin() && std::equal(w.begin(), e1, w2.begin()));
      e1 = std::remove_copy_if(q.begin(), q.end(), w.begin(), odd);
      e2 = std::remove_copy_if(par, q.begin(), q.end(), w2.begin(), odd);
      CHECK(e1 - w.begin() == e2 - w2.begin() && std::equal(w.begin(), e1, w2.begin()));
      std::vector<int> runs(n);
      for (std::size_t i = 0; i < n; i++) runs[i] = (int)(i / 3 + (i % 5000 == 0));
      e1 = std::unique_copy(runs.begin(), runs.end(), w.begin());
      e2 = std::unique_copy(par, runs.begin(), runs.end(), w2.begin());
      CHECK(e1 - w.begin() == e2 - w2.begin() && std::equal(w.begin(), e1, w2.begin()));
      auto p1 = std::partition_copy(q.begin(), q.end(), y1.begin(), n1.begin(), odd);
      auto p2 = std::partition_copy(par, q.begin(), q.end(), y2.begin(), n2.begin(), odd);
      CHECK(p1.first - y1.begin() == p2.first - y2.begin() && p1.second - n1.begin() == p2.second - n2.begin() &&
            std::equal(y1.begin(), p1.first, y2.begin()) && std::equal(n1.begin(), p1.second, n2.begin()));
      w = q, w2 = q;
      e1 = std::remove_if(w.begin(), w.end(), odd);
      e2 = std::remove_if(par, w2.begin(), w2.end(), odd);
      CHECK(e1 - w.begin() == e2 - w2.begin() && std::equal(w.begin(), e1, w2.begin()));
      w = q, w2 = q;
      e1 = std::remove(w.begin(), w.end(), 7);
      e2 = std::remove(par, w2.begin(), w2.end(), 7);
      CHECK(e1 - w.begin() == e2 - w2.begin() && std::equal(w.begin(), e1, w2.begin()));
      w = runs, w2 = runs;
      e1 = std::unique(w.begin(), w.end());
      e2 = std::unique(par, w2.begin(), w2.end());
      CHECK(e1 - w.begin() == e2 - w2.begin() && std::equal(w.begin(), e1, w2.begin()));
      w = q, w2 = q;
      e1 = std::stable_partition(w.begin(), w.end(), odd);
      e2 = std::stable_partition(par, w2.begin(), w2.end(), odd);
      CHECK(e1 - w.begin() == e2 - w2.begin() && w == w2 && std::is_partitioned(par, w2.begin(), w2.end(), odd) && !std::is_partitioned(par, q.begin(), q.end(), odd));
      w2 = q;
      e2 = std::partition(par, w2.begin(), w2.end(), odd);
      CHECK(e1 - w.begin() == e2 - w2.begin() && std::all_of(w2.begin(), e2, odd) && std::none_of(e2, w2.end(), odd));

      // two sorted ranges into one, of unequal lengths, and the order of equal elements
      std::vector<int> s1(q.begin(), q.begin() + 60001), s2(q.begin() + 60001, q.end()), mg(n), mg2(n);
      std::sort(s1.begin(), s1.end());
      std::sort(s2.begin(), s2.end());
      std::merge(s1.begin(), s1.end(), s2.begin(), s2.end(), mg.begin());
      CHECK(std::merge(par, s1.begin(), s1.end(), s2.begin(), s2.end(), mg2.begin()) == mg2.end() && mg == mg2);
      struct Tag { int key, from; };
      std::vector<Tag> t1(30000), t2(20000), tm(50000), tm2(50000);
      for (std::size_t i = 0; i < t1.size(); i++) t1[i] = Tag{(int)(i / 40), 1};
      for (std::size_t i = 0; i < t2.size(); i++) t2[i] = Tag{(int)(i / 25), 2};
      const auto by_key = [](const Tag &l, const Tag &r) { return l.key < r.key; };
      std::merge(t1.begin(), t1.end(), t2.begin(), t2.end(), tm.begin(), by_key);
      std::merge(par, t1.begin(), t1.end(), t2.begin(), t2.end(), tm2.begin(), by_key);
      bool same = true;
      for (std::size_t i = 0; i < tm.size(); i++) same = same && tm[i].key == tm2[i].key && tm[i].from == tm2[i].from;
      CHECK(same);

      // searches for a sequence
      std::vector<int> nd(20000, -1);   // (the sequences are in a large block: a DSP has no copy of a small one)
      std::copy(q.begin() + 50000, q.begin() + 50007, nd.begin());
      nd[101] = -2, nd[200] = -5, nd[201] = q[70000], nd[202] = -7, nd[203] = q[69000];
      const struct Seq { int *b, *e; int *begin() const { return b; } int *end() const { return e; } }
        pat{nd.data(), nd.data() + 7}, none{nd.data() + 100, nd.data() + 102}, some{nd.data() + 200, nd.data() + 204};
      CHECK(std::search(par, q.begin(), q.end(), pat.begin(), pat.end()) == std::search(q.begin(), q.end(), pat.begin(), pat.end()));
      CHECK(std::search(par, q.begin(), q.end(), none.begin(), none.end()) == q.end() && std::search(par, q.begin(), q.end(), pat.begin(), pat.begin()) == q.begin());
      CHECK(std::search(par, q.begin(), q.begin() + 3, pat.begin(), pat.end()) == q.begin() + 3);
      CHECK(std::search(par, q.end() - 7, q.end(), q.end() - 7, q.end()) == q.end() - 7);
      CHECK(std::find_end(par, runs.begin(), runs.end(), runs.begin() + 9, runs.begin() + 12) == std::find_end(runs.begin(), runs.end(), runs.begin() + 9, runs.begin() + 12));
      CHECK(std::find_end(par, q.begin(), q.end(), none.begin(), none.end()) == q.end() && std::find_end(par, q.begin(), q.end(), none.begin(), none.begin()) == q.end());
      CHECK(std::search_n(par, runs.begin(), runs.end(), 3, runs[n / 2]) == std::search_n(runs.begin(), runs.end(), 3, runs[n / 2]));
      CHECK(std::search_n(par, runs.begin(), runs.end(), 2, 5, std::greater<>()) == std::search_n(runs.begin(), runs.end(), 2, 5, std::greater<>()));
      CHECK(std::search_n(par, q.begin(), q.end(), n + 1, 0) == q.end() && std::search_n(par, q.begin(), q.end(), 0, 0) == q.begin());
      CHECK(std::find_first_of(par, q.begin(), q.end(), some.begin(), some.end()) == std::find_first_of(q.begin(), q.end(), some.begin(), some.end()));
      CHECK(std::find_first_of(par, q.begin(), q.end(), none.begin(), none.end()) == q.end());

      // heaps
      w = q;
      std::make_heap(w.begin(), w.end());
      CHECK(std::is_heap(par, w.begin(), w.end()) && std::is_heap_until(par, w.begin(), w.end()) == w.end());
      w[n - 5] = w[0] + 1;
      CHECK(!std::is_heap(par, w.begin(), w.end()) && std::is_heap_until(par, w.begin(), w.end()) == std::is_heap_until(w.begin(), w.end()));
      CHECK(std::is_heap_until(par, q.begin(), q.end(), std::greater<>()) == std::is_heap_until(q.begin(), q.end(), std::greater<>()));

      // rotations and moves
      w = q, w2 = q;
      CHECK(std::rotate(par, w2.begin(), w2.begin() + 12345, w2.end()) - w2.begin() == std::rotate(w.begin(), w.begin() + 12345, w.end()) - w.begin() && w == w2);
      CHECK(std::rotate(par, w2.begin(), w2.begin(), w2.end()) == w2.end() && std::rotate(par, w2.begin(), w2.end(), w2.end()) == w2.begin() && w == w2);
      CHECK(std::rotate_copy(par, q.begin(), q.begin() + 12345, q.end(), w2.begin()) == w2.end() && w == w2);
      std::fill(w2.begin(), w2.end(), 0);
      CHECK(std::move(par, q.begin(), q.end(), w2.begin()) == w2.end() && w2 == q);
      int *raw2 = static_cast<int *>(::operator new(n * sizeof(int)));
      CHECK(std::uninitialized_move(par, q.begin(), q.end(), raw2) == raw2 + n && std::equal(q.begin(), q.end(), raw2));
      auto um = std::uninitialized_move_n(par, w.begin(), 5000, raw2);
      CHECK(um.first == w.begin() + 5000 && um.second == raw2 + 5000 && raw2[4999] == w[4999] && raw2[5000] == q[5000]);
      ::operator delete(raw2);

      // the set operations: ranges with repeated elements, some in one range only and in different numbers
      std::vector<int> sa(60000), sb(45000);
      for (std::size_t i = 0; i < sa.size(); i++) sa[i] = q[i] % 20000;
      for (std::size_t i = 0; i < sb.size(); i++) sb[i] = q[n - 1 - i] % 25000 - 2000;
      std::sort(sa.begin(), sa.end());
      std::sort(sb.begin(), sb.end());
      std::vector<int> so(sa.size() + sb.size()), so2(so.size());
      e1 = std::set_union(sa.begin(), sa.end(), sb.begin(), sb.end(), so.begin());
      e2 = std::set_union(par, sa.begin(), sa.end(), sb.begin(), sb.end(), so2.begin());
      CHECK(e1 - so.begin() == e2 - so2.begin() && std::equal(so.begin(), e1, so2.begin()));
      CHECK(std::includes(par, so2.begin(), e2, sa.begin(), sa.end()) && std::includes(par, so2.begin(), e2, sb.begin(), sb.end()) &&
            !std::includes(par, sa.begin(), sa.end(), sb.begin(), sb.end()) && std::includes(par, sa.begin(), sa.end(), sb.begin(), sb.begin()));
      CHECK(std::includes(par, sa.begin(), sa.end(), sa.begin() + 7, sa.end() - 9) == std::includes(sa.begin(), sa.end(), sa.begin() + 7, sa.end() - 9));
      e1 = std::set_intersection(sa.begin(), sa.end(), sb.begin(), sb.end(), so.begin());
      e2 = std::set_intersection(par, sa.begin(), sa.end(), sb.begin(), sb.end(), so2.begin());
      CHECK(e1 - so.begin() == e2 - so2.begin() && std::equal(so.begin(), e1, so2.begin()));
      CHECK(!std::includes(par, sa.begin(), sa.end(), so2.begin(), e2) == !std::includes(sa.begin(), sa.end(), so2.begin(), e2));
      e1 = std::set_difference(sa.begin(), sa.end(), sb.begin(), sb.end(), so.begin());
      e2 = std::set_difference(par, sa.begin(), sa.end(), sb.begin(), sb.end(), so2.begin());
      CHECK(e1 - so.begin() == e2 - so2.begin() && std::equal(so.begin(), e1, so2.begin()));
      e1 = std::set_difference(sb.begin(), sb.end(), sa.begin(), sa.end(), so.begin(), std::less<>());
      e2 = std::set_difference(par, sb.begin(), sb.end(), sa.begin(), sa.end(), so2.begin(), std::less<>());
      CHECK(e1 - so.begin() == e2 - so2.begin() && std::equal(so.begin(), e1, so2.begin()));
      e1 = std::set_symmetric_difference(sa.begin(), sa.end(), sb.begin(), sb.end(), so.begin());
      e2 = std::set_symmetric_difference(par, sa.begin(), sa.end(), sb.begin(), sb.end(), so2.begin());
      CHECK(e1 - so.begin() == e2 - so2.begin() && std::equal(so.begin(), e1, so2.begin()));
      // (which range an element of the result comes from)
      std::vector<Tag> tu(50000), tu2(50000);
      auto u1 = std::set_union(t1.begin(), t1.end(), t2.begin(), t2.end(), tu.begin(), by_key);
      auto u2 = std::set_union(par, t1.begin(), t1.end(), t2.begin(), t2.end(), tu2.begin(), by_key);
      same = u1 - tu.begin() == u2 - tu2.begin();
      for (std::size_t i = 0; same && i < static_cast<std::size_t>(u1 - tu.begin()); i++) same = tu[i].key == tu2[i].key && tu[i].from == tu2[i].from;
      CHECK(same);
      u1 = std::set_intersection(t1.begin(), t1.end(), t2.begin(), t2.end(), tu.begin(), by_key);
      u2 = std::set_intersection(par, t1.begin(), t1.end(), t2.begin(), t2.end(), tu2.begin(), by_key);
      same = u1 - tu.begin() == u2 - tu2.begin();
      for (std::size_t i = 0; same && i < static_cast<std::size_t>(u1 - tu.begin()); i++) same = tu[i].key == tu2[i].key && tu[i].from == tu2[i].from;
      CHECK(same);
      // the two runs of a range into one
      w = q, w2 = q;
      std::sort(w.begin(), w.begin() + 30011);
      std::sort(w.begin() + 30011, w.end());
      w2 = w;
      std::inplace_merge(w.begin(), w.begin() + 30011, w.end());
      std::inplace_merge(par, w2.begin(), w2.begin() + 30011, w2.end());
      CHECK(w == w2);

      // memory without objects yet
      int *raw = static_cast<int *>(::operator new(n * sizeof(int)));
      std::uninitialized_fill(par, raw, raw + n, 4);
      CHECK(raw[0] == 4 && raw[n - 1] == 4 && std::uninitialized_fill_n(par, raw, 100, 6) == raw + 100 && raw[99] == 6 && raw[100] == 4);
      CHECK(std::uninitialized_copy(par, q.begin(), q.end(), raw) == raw + n && std::equal(q.begin(), q.end(), raw));
      CHECK(std::uninitialized_copy_n(par, mg.begin(), 1000, raw) == raw + 1000 && raw[999] == mg[999] && raw[1000] == q[1000]);
      ::operator delete(raw);

      // more searches and comparisons
      CHECK(std::minmax_element(par, q.begin(), q.end()) == std::minmax_element(q.begin(), q.end()));
      CHECK(std::adjacent_find(par, runs.begin(), runs.end()) == std::adjacent_find(runs.begin(), runs.end()));
      CHECK(std::adjacent_find(par, mg.begin(), mg.end(), std::greater<>()) == mg.end());
      std::vector<int> q2(q);
      CHECK(std::equal(par, q.begin(), q.end(), q2.begin(), q2.end()) && !std::equal(par, q.begin(), q.end(), q2.begin(), q2.end() - 1));
      CHECK(std::mismatch(par, q.begin(), q.end(), q2.begin(), q2.end() - 9).first == q.end() - 9);
      CHECK(!std::lexicographical_compare(par, q.begin(), q.end(), q2.begin(), q2.end()) && std::lexicographical_compare(par, q.begin(), q.end() - 1, q2.begin(), q2.end()));
      q2[n - 3] += 1;
      CHECK(std::lexicographical_compare(par, q.begin(), q.end(), q2.begin(), q2.end()) && !std::lexicographical_compare(par, q2.begin(), q2.end(), q.begin(), q.end()));
      w2 = q;
      std::nth_element(par, w2.begin(), w2.begin() + n / 2, w2.end());
      w = q;
      std::sort(w.begin(), w.end());
      CHECK(w2[n / 2] == w[n / 2]);
      w2 = q;
      std::partial_sort(par, w2.begin(), w2.begin() + 100, w2.end());
      CHECK(std::equal(w.begin(), w.begin() + 100, w2.begin()));
    }

    std::vector<double> ds(n);
    for (std::size_t i = 0; i < n; i++) ds[i] = std::sqrt((double)q[i]) - 10;
    std::vector<double> dw(ds);
    std::sort(dw.begin(), dw.end());
    std::sort(par, ds.data(), ds.data() + n);
    CHECK(ds == dw);
  }

  std::printf("stdpar algo: %d wrong\n", wrong);
  return wrong != 0;
}
