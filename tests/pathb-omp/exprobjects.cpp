// Objects that a clause's expression makes are destroyed after it.
#include <cstdio>
int live, made;
struct A { int v; A(int v) : v(v) { live++; made++; } A(const A &a) : v(a.v) { live++; made++; } ~A() { live--; } };
int val(const A &a) { return live == 1 ? a.v : -1; }
int main() {
  int n = 0, c = 0;
#pragma omp parallel if (val(A(1))) num_threads(val(A(3)))
#pragma omp atomic
  n++;
#pragma omp parallel for schedule(static, val(A(2))) num_threads(2) reduction(+ : c)
  for (int i = 0; i < 10; i++) c += i;
#pragma omp for schedule(dynamic, val(A(3)))
  for (int i = 0; i < 10; i++) c += i;
#pragma omp task if (val(A(0))) final(val(A(1))) shared(n)
  n += 10;
  std::printf("%d %d %d %d\n", n, c, live, made >= 6);
}
