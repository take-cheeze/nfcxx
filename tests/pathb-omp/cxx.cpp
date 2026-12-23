// C++: templates, references, lambdas, methods, exceptions inside a region, objects local to a region, range loops
#include <atomic>
#include <cstdio>
#include <omp.h>
#include <stdexcept>
#include <string>
#include <vector>
static std::atomic<int> live{0}, made{0};
struct Obj {
  int v;
  explicit Obj(int x) : v(x) { live++; made++; }
  Obj(const Obj &o) : v(o.v) { live++; made++; }
  ~Obj() { live--; }
};
template <class T> T total(const std::vector<T> &v) {
  T s = 0;
#pragma omp parallel for reduction(+ : s) schedule(dynamic, 3)
  for (std::size_t i = 0; i < v.size(); i++) s += v[i];
  return s;
}
template <int Threads, class F> int run(F f) {
  int n = 0, threads = Threads;
#pragma omp parallel num_threads(threads)
  {
#pragma omp atomic
    n += f(omp_get_thread_num());
  }
  return n;
}
struct Acc {
  int k = 0;
  std::vector<int> d;
  void fill(int n) {
    d.assign(n, 0);
#pragma omp parallel for
    for (int i = 0; i < n; ++i) d[i] = i + k;
  }
  int sum() const {
    int r = 0;
    auto body = [&](int n) {
#pragma omp for
      for (int i = 0; i < n; i++) {
#pragma omp atomic
        r += d[i];
      }
    };
#pragma omp parallel
    body((int)d.size());
    return r;
  }
};
static void swap_all(int &a, int &b, int (&arr)[3]) {
#pragma omp parallel firstprivate(a) reduction(+ : b) num_threads(4)
  {
    a++;
    b += a;
#pragma omp critical
    arr[1]++;
  }
}
namespace ns { int counter = 5; static int hidden = 1; }
using namespace ns;
int main() {
  omp_set_dynamic(0);
  omp_set_num_threads(4);
  std::vector<double> d(1000, 0.25);
  std::vector<int> v(1000);
  for (int i = 0; i < 1000; i++) v[i] = i;
  std::printf("total %g %d\n", total(d), total(v));
  int base = 10;
  std::printf("lambda %d\n", run<3>([&](int t) { return base + t; }));
  Acc a;
  a.k = 2;
  a.fill(100);
  std::printf("member %d\n", a.sum());
  int x = 1, y = 100, arr[3] = {0, 0, 0};
  swap_all(x, y, arr);
  std::printf("references %d %d %d\n", x, y, arr[1]);
  int caught = 0;
#pragma omp parallel for
  for (int i = 0; i < 64; i++) {
    Obj o(i);
    try {
      Obj q(o);
      if (i % 3 == 0) throw std::runtime_error("x" + std::to_string(i));
      if (i % 5 == 0) throw i;
    } catch (const std::exception &e) {
#pragma omp atomic
      caught += (int)std::string(e.what()).size() * 100;
    } catch (int) {
#pragma omp atomic
      caught++;
    }
  }
  std::printf("caught %d live %d made %d\n", caught, live.load(), made.load());
  try {
    Obj outer(1);
#pragma omp parallel
    {
      Obj in(outer.v);
#pragma omp critical
      caught += in.v;
    }
    if (caught) throw std::string("after");
  } catch (std::string &s) {
    std::printf("%s %d %d\n", s.c_str(), caught, live.load());
  }
  int handled = 0;
  try {
    throw 20;
  } catch (int e) {
    int extra = 2;
#pragma omp parallel for reduction(+ : handled)
    for (int i = 0; i < 10; i++) {
      Obj o(i);
      try {
        if (i & 1) throw e;
      } catch (int f) {
        handled += f + extra;
      }
    }
  }
  std::printf("in a handler %d live %d\n", handled, live.load());
  int rs = 0, ra[5] = {1, 2, 3, 4, 5};
#pragma omp parallel for reduction(+ : rs)
  for (int &e : ra) rs += e;
  std::printf("range %d\n", rs);
  int cc = 0;
#pragma omp parallel for collapse(2) reduction(+ : cc)
  for (int i = 0; i < 10; i++)
    for (unsigned j = 3; j < 13; j += 2) cc += i * (int)j;
  int i, j;
#pragma omp parallel for collapse(2) reduction(+ : cc) private(j)
  for (i = 0; i < 10; i++)
    for (j = 0; j < 4; j++) cc += i * j;
  std::printf("collapse %d\n", cc);
  std::vector<std::string> names(8);
#pragma omp parallel
#pragma omp single
  for (std::size_t q = 0; q < names.size(); q++) {
#pragma omp task shared(names)
    names[q] = std::string(q + 1, 'a' + (char)q);
  }
  std::string joined;
  for (auto &n : names) joined += n;
  std::printf("tasks %s\n", joined.c_str());
  // the declaration in a loop's head belongs to the construct
  int left = 40, taken = 0, each = 0, secs = 0;
#pragma omp parallel
  for (int k = 0; k < 10; k++)
#pragma omp atomic
    each += k;
#pragma omp parallel
#pragma omp critical
  while (int got = left > 0 ? left-- : 0) {
    taken += got;
    if (left % 10 == 0) break;
  }
#pragma omp parallel
#pragma omp critical
  for (int k = 0; int got = left > 0 ? left-- : 0; k++) taken += got + 0 * k;
#pragma omp parallel
#pragma omp for
  for (int k = 0; k < 10; k++)
#pragma omp critical
    for (int m = 0; m < k; m++) each++;
#pragma omp parallel sections reduction(+ : secs)
  {
    for (int k = 0; k < 3; k++) secs++;
#pragma omp section
    for (int k = 0; k < 4; k++) secs += 10;
  }
#pragma omp parallel
#pragma omp single
#pragma omp task
  for (int &e : ra)
#pragma omp task shared(each, e)
#pragma omp atomic
    each += 100;
  std::printf("loop heads %d %d %d %d\n", each, taken, left, secs);
#pragma omp parallel
#pragma omp critical(ns_lock)
  counter += hidden;
  std::printf("namespace %d\n", counter);
  return 0;
}
