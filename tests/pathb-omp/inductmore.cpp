// More places for the clause induction: under another directive, in each other, between loops, members of an object, in tasks of tasks.
#include <cstdio>
#include <omp.h>
struct S { int v = 2, w[2] = {1, 2};
  int go(int n) { int bad = 0;
#pragma omp parallel for induction(step(3), + : v, w) reduction(+ : bad) schedule(static, 2)
    for (int i = 0; i < n; i++) { bad += v != 2 + 3 * i || w[1] != 2 + 3 * i; v += 3; w[0] += 3; w[1] += 3; }
    return bad; } };
int main() {
  int bad = 0, x = 7, y = 0;
#pragma omp parallel firstprivate(x) reduction(+ : bad) num_threads(3)
  {
    x += omp_get_thread_num() * 0;
#pragma omp for induction(step(2), + : x) schedule(dynamic)
    for (int i = 0; i < 30; i++) { bad += x != 7 + 2 * i; x += 2; }
    bad += x != 67 && x != 7;
  }
#pragma omp parallel reduction(+ : bad)
#pragma omp for induction(step(2), + : x) nowait
  for (int i = 0; i < 30; i++) { bad += x != 7 + 2 * i; x += 2; }
  printf("%d %d\n", bad, x);
#pragma omp parallel for induction(step(10), + : y) reduction(+ : bad) collapse(2) schedule(static, 3)
  for (int i = 0; i < 6; i++) {
    int base = i;
    for (int j = 0; j < 4; j++) { bad += y != 10 * (base * 4 + j); y += 10; }
  }
  printf("%d %d\n", bad, y);
  y = 0;
#pragma omp parallel for induction(step(100), + : y) reduction(+ : bad)
  for (int i = 0; i < 8; i++) {
    int z = y;
#pragma omp simd induction(step(1), + : z) reduction(+ : bad)
    for (int j = 0; j < 5; j++) { bad += z != i * 100 + j; z++; }
    bad += z != i * 100 + 5;
    y += 100;
  }
  printf("%d %d\n", bad, y);
  S s;
  bad = s.go(25);
  printf("%d %d %d\n", bad, s.v, s.w[0]);
  long p = 1;
#pragma omp parallel master taskloop simd induction(strict, * , step(-2) : p) reduction(+ : bad) num_tasks(5)
  for (int i = 0; i < 20; i++) { bad += p != (i % 2 ? -1 : 1) * (1L << i); p *= -2; }
  printf("%d %ld\n", bad, p);
  x = 0;
#pragma omp target simd induction(step(2), + : x) reduction(+ : bad)
  for (int i = 0; i < 9; i++) { bad += x != 2 * i; x += 2; }
  printf("%d %d\n", bad, x);
  if (x == 18)
#pragma omp parallel for induction(step(1), + : x)
    for (int i = 0; i < 9; i++) x++;
  else x = 0;
  printf("%d\n", x);
  auto f = [=]() mutable {
#pragma omp parallel for induction(step(p > 0 ? 1 : 2), + : x)
    for (int i = 0; i < 9; i++) x += 1;
    return x; };
  printf("%d\n", f());
#pragma omp declare_induction(down : int) inductor(omp_var -= omp_step) collector(omp_step * omp_idx)
#pragma omp parallel for induction(step(2), down : x)
  for (int i = 0; i < 9; i++) x -= 2;
  printf("%d\n", x);
}
