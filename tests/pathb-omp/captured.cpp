// A task in a lambda copies the objects of classes that the lambda captured by copy, as firstprivate would; one captured by
// reference, or used in a parallel region of the lambda, is shared.
#include <atomic>
#include <cstdio>
#include <string>
#include <vector>
std::atomic<int> copies;
struct S {
  int v;
  S(int n) : v(n) {}
  S(const S &o) : v(o.v) { ++copies; }
};
int main() {
  S a(1), b(2);
  std::string s = "a string that is long enough for the heap";
  std::vector<int> v{1, 2, 3};
  int n = 5, r1 = 0, r2 = 0, r3 = 0;
  copies = 0;
  auto f = [a, &b, s, v, n, &r1]() mutable {
#pragma omp task shared(r1)
    {
      a.v += 10; b.v += 10; s += "!"; v.push_back(4);
      r1 = a.v + b.v + (int)s.size() + (int)v.size() + n;
    }
#pragma omp taskwait
    return a.v * 1000 + (int)s.size() * 10 + (int)v.size();      // the lambda's own objects are as they were
  };
  int c0 = copies;
  int after = f();
  std::printf("%d %d %d %d\n", r1, after, b.v, copies - c0);
  auto g = [a, s, &r2, &r3]() mutable {
#pragma omp parallel num_threads(2)
#pragma omp single
    {
#pragma omp task
      { a.v += 100; s += "?"; }      // in the region the captured objects are shared
#pragma omp taskwait
      r2 = a.v + (int)s.size();
    }
#pragma omp task firstprivate(a) shared(r3)
    { a.v += 7; r3 = a.v; }
#pragma omp taskwait
    return a.v;
  };
  int c1 = copies;
  int ga = g();
  std::printf("%d %d %d %d\n", r2, r3, ga, copies - c1);
}
