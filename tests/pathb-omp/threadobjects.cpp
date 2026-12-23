#include <cstdio>
#include <string>
#include <atomic>
#include <vector>
std::atomic<int> made, gone;
struct S { int a; S() : a(5) { made++; } S(const S &o) : a(o.a) { made++; } S &operator=(const S &o) { a = o.a; return *this; } ~S() { gone++; } };
extern S s;
#pragma omp threadprivate(s)
S s;
int f() { return 42; }
extern int dyn;
#pragma omp threadprivate(dyn)
int dyn = f();
extern std::string name;
#pragma omp threadprivate(name)
std::string name = "a name that is long enough to be allocated";
namespace N { int c = 3; extern S t; namespace M { long d = 9; }
#pragma omp threadprivate(c, t)
S t;
}
#pragma omp threadprivate(N::M::d)
struct K { static int m; static std::vector<int> v;
#pragma omp threadprivate(m, v)
  static int get() { return ++m; } };
int K::m = 7; std::vector<int> K::v(3, 4);
extern int later;
#pragma omp threadprivate(later)
int later = 17;
template <class T> T ff(T x) { static S loc; static int k = f();
#pragma omp threadprivate(loc, k)
  loc.a += x; k += x; return loc.a + k; }
int main() {
  int sum = 0, d = 0, len = 0, n = 0, k = 0, g = 0, l = 0;
  s.a = 100; name = "main"; N::t.a = 8; dyn = 1;
#pragma omp parallel num_threads(4) reduction(+ : sum, d, len, n, k, g, l)
  { sum += s.a; d += dyn; len += name.size(); n += N::c + N::t.a + N::M::d; K::v.push_back(1); k += K::get() + K::v.size(); g += ff(1) + ff(2); l += later; }
  printf("%d %d %d %d %d %d %d\n", sum, d, len, n, k, g, l);
#pragma omp parallel num_threads(4) copyin(s, name, N::t, dyn) reduction(+ : sum, len, n, d)
  { sum += s.a; len += name.size(); n += N::t.a; d += dyn; s.a++; }
  printf("%d %d %d %d %d\n", sum, len, n, d, s.a);
  return 0;
}
