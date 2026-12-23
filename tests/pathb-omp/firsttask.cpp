#include <cstdio>
#include <string>
#include <vector>
struct P { int v; P(int x = 0) : v(x) {} P(const P &o) : v(o.v + 100) {} ~P() { v = -1; } };
namespace N { P np(3); std::string s = "global string that is long"; }
struct M { int m; P p; std::string s; std::vector<int> vec;
  void run() { int out = 0; std::string all;
#pragma omp parallel num_threads(3)
#pragma omp single
    for (int i = 0; i < 4; i++) { m = i; s = "member number " + std::to_string(i); vec.push_back(i);
#pragma omp task firstprivate(m, p, s, vec)
      {
#pragma omp critical
        out += m * 10 + p.v + s.size() + vec.size(); m = 77; s += "x"; vec.clear();
      } }
    printf("%d %d %d %s %zu\n", out, m, p.v, s.c_str(), vec.size()); } };
int main() {
  M x; x.p.v = 5; x.run();
  int cap = 4; P cp(9); std::string cs = "captured by the lambda expression"; long total = 0;
  auto f = [&, cp]() mutable {
#pragma omp parallel num_threads(3)
#pragma omp single
    for (int i = 0; i < 5; i++) { cap = i; cp.v = i; cs[0] = 'a' + i;
#pragma omp task firstprivate(cap, cp, cs, N::np, N::s) shared(total)
      { cap += cp.v; cs += "!"; N::np.v++; N::s += "?";
#pragma omp atomic
        total += cap + cs.size() + cs[0] + N::np.v + N::s.size(); } } };
  f();
#pragma omp parallel num_threads(3)
#pragma omp single
#pragma omp taskloop firstprivate(N::s, x) shared(total)
  for (int i = 0; i < 6; i++) { N::s += "z"; 
#pragma omp atomic
    total += N::s.size() > 26; }
  auto [a, b] = std::pair<int, std::string>(3, "bound");
#pragma omp parallel num_threads(2)
#pragma omp single
#pragma omp task firstprivate(a, b)
  { a++; b += "q";
#pragma omp atomic
  total += a + b.size(); }
  printf("%ld %d %s %d %zu %d %s\n", total, cap, cs.c_str(), N::np.v, N::s.size(), a, b.c_str());
}
