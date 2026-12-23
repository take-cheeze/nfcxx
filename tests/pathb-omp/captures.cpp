#include <atomic>
#include <cstdio>
#include <memory>
#include <omp.h>
#include <stdexcept>
#include <string>
#include <vector>
static std::atomic<int> live(0);
struct T { std::string s; T() : s("fresh") { live++; } T(const T &o) : s(o.s) { live++; } T &operator=(const T &o) { s = o.s; return *this; } ~T() { live--; } };
struct NoDefault { int k; explicit NoDefault(int x) : k(x) { live++; } NoDefault(const NoDefault &o) : k(o.k) { live++; } ~NoDefault() { live--; } };
struct W {
  int n; std::vector<int> d; T t;
  W() : n(4), d(40, 2) {}
  int run() {
    int s = 0, w = n;
#pragma omp parallel num_threads(n) reduction(+ : s)
#pragma omp for schedule(dynamic, n / 2)
    for (int x : d) s += x * n;
#pragma omp parallel for if (d.size() > 10) num_threads(w > 2 ? 2 : 1) reduction(+ : s)
    for (auto it = d.begin(); it != d.end(); ++it) { try { if (*it == 2) throw std::runtime_error("x"); } catch (const std::exception &) { s++; } }
    return s;
  }
  int tasks() {
    int s = 0;
    auto me = std::make_shared<int>(7);
#pragma omp parallel
#pragma omp single
    for (int i = 0; i < 10; i++)
#pragma omp task firstprivate(me) shared(s) if (i % n) final(i > n)
    {
#pragma omp critical(name)
      s += *me + i;
    }
    return s + (int)me.use_count();
  }
};
template <class X> static int gen(X x, int n) {
  int c = 0;
T local = x;
#pragma omp parallel for firstprivate(x) lastprivate(x) num_threads(n) reduction(+ : c)
  for (int i = 0; i < 12; i++) { x.s = local.s + std::to_string(i); c += i; }
#pragma omp parallel firstprivate(x) num_threads(n) reduction(+ : c)
  {
    c += x.s == "fresh11"; x.s += "more";
#pragma omp for private(local)
    for (int i = 0; i < 12; i++) c += local.s.size() > 5;
  }
  return c;
}
static int nested(std::vector<std::vector<int>> &vv) {
  int s = 0;
#pragma omp parallel for reduction(+ : s)
  for (auto &v : vv) {
    int in = 0;
#pragma omp parallel for reduction(+ : in) num_threads(2)
    for (auto x : v) in += x;
    s += in;
  }
  return s;
}
int main() {
  W w;
  printf("w %d %d\n", w.run(), w.tasks());
  printf("gen %d\n", gen(T(), 3));
  std::vector<std::vector<int>> vv(6, std::vector<int>(5, 3));
  printf("nested %d\n", nested(vv));
  NoDefault nd(12); int bad = 0;
#pragma omp parallel firstprivate(nd) reduction(+ : bad)
  { bad += nd.k != 12; nd.k = omp_get_thread_num(); }
  T a[3]; a[1].s = "one";
#pragma omp parallel
#pragma omp single
#pragma omp task firstprivate(a, nd) shared(bad)
  { bad += a[1].s != "one" || nd.k != 12; a[1].s = "changed"; }
  printf("bad %d %s\n", bad, a[1].s.c_str());
  std::string str = "s"; int cap = 5; const int lim = 3;
  auto f = [=, &str](int m) mutable {
    int r = 0;
#pragma omp parallel num_threads(lim) firstprivate(cap, str) reduction(+ : r)
    { cap += m; str += "t"; r += cap + (int)str.size(); }
#pragma omp parallel for private(cap) lastprivate(str)
    for (int i = 0; i < 8; i++) { cap = i; str = std::string(cap, 'z'); }
    return r * 100 + cap;
  };
  int fr = f(2);
  printf("lam %d %s\n", fr, str.c_str());
  int cc = 0;
  auto g = [&] {
#pragma omp parallel
#pragma omp single
#pragma omp taskgroup
    for (int i = 0; i < 5; i++)
#pragma omp task
      {
#pragma omp atomic
        cc += i;
      }
  };
  g();
  printf("cc %d live %d\n", cc, live.load());
  int early = 0;
#pragma omp parallel for reduction(+ : early)
  for (auto &v : vv) { for (int x : v) { if (x == 3) break; early++; } if (v.empty()) continue; early += 10; }
  printf("early %d\n", early);
}
