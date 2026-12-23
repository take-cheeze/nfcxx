#include <cstdio>
#include <string>
static int g1(std::string x, std::string y, int n) {
  int c = 0;
#pragma omp parallel num_threads(n)
#pragma omp single
  for (int i = 0; i < 9; i++) {
#pragma omp task firstprivate(x, i) shared(c)
    { x += std::to_string(i);
#pragma omp atomic
      c += (int)x.size(); }
#pragma omp task shared(y)
    { 
#pragma omp critical
      y += "k"; }
  }
  return c * 100 + (int)y.size() + (int)x.size();
}
static int g2(const std::string &r, std::string &m) {
  int c = 0;
#pragma omp parallel for firstprivate(r) lastprivate(m) reduction(+ : c)
  for (int i = 0; i < 10; i++) { c += (int)r.size(); m = std::to_string(i * 1000); }
#pragma omp parallel
#pragma omp single
#pragma omp task firstprivate(m) shared(c)
  { m += "zz"; c += (int)m.size(); }
  return c;
}
int main() { std::string m; printf("%d\n", g1("abc", "de", 4)); int k = g2("four", m); printf("%d %s\n", k, m.c_str()); }
