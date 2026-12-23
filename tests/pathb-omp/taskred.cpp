#include <cstdio>
#include <vector>
#pragma omp declare reduction(app : std::vector<int> : omp_out.insert(omp_out.end(), omp_in.begin(), omp_in.end()))
int main() { int s = 1, a[6] = { 0 }; std::vector<int> v; long t = 0; int g = 0;
#pragma omp parallel reduction(task, + : s) reduction(task, app : v) num_threads(4)
  { s++;
#pragma omp single
    for (int i = 0; i < 20; i++)
#pragma omp task in_reduction(+ : s) in_reduction(app : v)
    { s += i; v.push_back(i);
#pragma omp task in_reduction(+ : s)
      s += 100; } }
  printf("%d %zu\n", s, v.size());
#pragma omp parallel
#pragma omp for reduction(task, + : t, a[0:6])
  for (int i = 0; i < 12; i++) { t += i; a[i % 6]++;
#pragma omp task in_reduction(+ : t, a[1:3])
    { t += 1000; a[1 + i % 3] += 10; } }
  printf("%ld %d %d %d %d\n", t, a[0], a[1], a[3], a[5]);
#pragma omp parallel reduction(+ : g)
  { 
#pragma omp taskgroup task_reduction(+ : g)
    { 
#pragma omp task in_reduction(+ : g)
      { g += 3;
#pragma omp task in_reduction(+ : g)
        g += 4; } }
    if (g != 7) printf("no\n"); }
  printf("%d\n", g);
#pragma omp parallel sections reduction(task, + : g)
  {
#pragma omp section
#pragma omp task in_reduction(+ : g)
    g += 10;
#pragma omp section
    g += 20; }
  printf("%d\n", g); }
