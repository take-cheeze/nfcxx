// tile and unroll under each other, under taskloop and under distribute parallel for.
#include <atomic>
#include <cstdio>
#include <vector>
int main() {
  int o[200], n = 0, i, j, last = -1, c = 0;
  static int hit[40][30];
  // tiles of 4 of the tiles of 2 by 3: the order of the iterations
#pragma omp tile sizes(2)
#pragma omp tile sizes(2, 3)
  for (i = 0; i < 9; i++) for (j = 0; j < 4; j++) o[n++] = i * 10 + j;
  for (int k = 0; k < n; k++) std::printf("%d ", o[k]);
  std::printf("| %d %d %d\n", n, i, j);
  n = 0;
#pragma omp tile sizes(3)
#pragma omp unroll partial(2)
  for (i = 10; i > 0; i--) o[n++] = i;
  for (int k = 0; k < n; k++) std::printf("%d ", o[k]);
  std::printf("| %d %d\n", n, i);
#pragma omp parallel for collapse(2) num_threads(3) reduction(+ : c) schedule(dynamic)
#pragma omp tile sizes(2, 2)
#pragma omp tile sizes(3, 4)
  for (int x = 0; x < 40; x++) for (int y = 0; y < 30; y++) { hit[x][y]++; c += x * y; }
#pragma omp parallel num_threads(4)
#pragma omp single
#pragma omp taskloop collapse(2) grainsize(2) lastprivate(last)
#pragma omp tile sizes(7, 4)
  for (int x = 0; x < 40; x++) for (int y = 0; y < 30; y++) { hit[x][y] += 10; last = x * 100 + y; }
#pragma omp parallel num_threads(4)
#pragma omp single
#pragma omp taskloop num_tasks(5) private(j) lastprivate(i)
#pragma omp unroll partial(3)
  for (i = 0; i < 40; i++) for (j = 0; j < 30; j++) hit[i][j] += 100;
#pragma omp teams distribute parallel for collapse(2) num_teams(2) thread_limit(2) reduction(+ : c)
#pragma omp tile sizes(6, 5)
  for (int x = 0; x < 40; x++) for (int y = 0; y < 30; y++) {
#pragma omp atomic
    hit[x][y] += 1000;
    c++;
  }
  int bad = 0;
  for (auto &r : hit) for (int v : r) bad += v != 1111;
  std::printf("%d %d %d %d\n", bad, c, last, i);
  // iterators
  std::vector<int> v(50, 1);
  std::atomic<int> sum(0);
#pragma omp parallel for num_threads(3)
#pragma omp unroll partial(2)
#pragma omp tile sizes(4)
  for (auto it = v.begin(); it != v.end(); ++it) sum += *it;
#pragma omp parallel num_threads(3)
#pragma omp single
#pragma omp taskloop
#pragma omp tile sizes(4)
  for (int &x : v) sum += x;
  std::printf("%d\n", sum.load());
}
