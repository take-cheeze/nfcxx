// a stand-alone directive before a statement that the compiler takes apart: `return` with destructors to run, a declaration.
#include <cstdio>
#include <string>
#include <unistd.h>
struct Guard { int *p; explicit Guard(int *q) : p(q) {} ~Guard() { ++*p; } };
static int ends;
static int sum(int n) {
  Guard g(&ends);
  std::string s(40, 'x');
  int c = 0;
#pragma omp task shared(c)
  { usleep(2000); c = n; }
#pragma omp taskwait
  return c + (int)s.size();
}
static int decl(int n) {
  int c = 0;
#pragma omp task shared(c) depend(out : c)
  { usleep(2000); c = n; }
#pragma omp taskwait depend(in : c)
  std::string s = std::to_string(c);
#pragma omp task shared(c)
  { usleep(1000); c = 1000; }
#pragma omp taskwait
#pragma omp critical
  s += std::to_string(c);
  return (int)std::stol(s);
}
int main() {
  int a = 0, b = 0;
#pragma omp parallel num_threads(4)
#pragma omp single
  { a = sum(5); b = decl(7); }
  std::printf("%d %d %d\n", a, b, ends);
}
