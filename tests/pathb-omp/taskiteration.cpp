// task_iteration: the dependences of each iteration of a taskloop.
#include <omp.h>
#include <cstdio>
#include <vector>

template <class T> void chain(std::vector<T> &v) {
  int n = (int)v.size();
#pragma omp parallel masked taskloop num_threads(4) shared(v)
  for (int i = 1; i < n; i++) {
#pragma omp task_iteration depend(in : v[i - 1]) depend(out : v[i])
    v[i] = v[i - 1] + 1;
  }
}

int main() {
  int x[16] = {0}, s = 0, bad = 0;
#pragma omp parallel num_threads(4)
#pragma omp single
#pragma omp taskloop grainsize(1)
  for (int i = 1; i < 16; i++) {
#pragma omp task_iteration depend(in : x[i - 1]) depend(out : x[i])
    x[i] = x[i - 1] + i;
  }
  std::printf("%d\n", x[15]);

  // two of them, with `if`, a nest, a reduction, and a variable of the loop that is declared before
  int g[5][5] = {{0}}, i = 77;
  for (int k = 0; k < 5; k++) g[0][k] = g[k][0] = 1;
#pragma omp parallel num_threads(3)
#pragma omp single
#pragma omp taskloop collapse(2) reduction(+ : s) priority(1)
  for (int j = 1; j < 5; j++)
    for (int k = 1; k < 5; k++) {
#pragma omp task_iteration depend(in : g[j - 1][k], g[j][k - 1]) depend(out : g[j][k])
#pragma omp task_iteration if(k > 3) depend(inout : s)
      g[j][k] = g[j - 1][k] + g[j][k - 1];
      s += g[j][k];
    }
  std::printf("%d %d\n", g[4][4], s);

#pragma omp parallel num_threads(3) firstprivate(i)
#pragma omp single
  {
#pragma omp taskloop nogroup shared(x)
    for (i = 0; i < 8; i++)
#pragma omp task_iteration depend(iterator(int q = 0 : 2), inout : x[i + q]) if(task_iteration : i > 0)
      x[i]++;
#pragma omp taskwait
    if (i != 77) bad = 1;
  }
  std::printf("%d %d\n", x[7], bad);

  std::vector<long> v(20);
  chain(v);
  std::printf("%ld\n", v[19]);
}
