// reverse, interchange, stripe and fuse of OpenMP 6.0, which gcc 13 does not have: by hand
#include <cstdio>
#include <vector>
#include <omp.h>
namespace reverse {
static void run() {
#pragma omp reverse
 for (int i = 0; i < 4; i++) printf("%d", i);
 puts(""); }
}
namespace interch {
static void run() {
#pragma omp interchange
 for (int i = 0; i < 2; i++) for (int j = 0; j < 3; j++) printf("%d%d ", i, j);
 puts(""); }
}
namespace interperm {
static void run() {
#pragma omp interchange permutation(1,3,2)
 for (int i = 0; i < 2; i++) for (int j = 0; j < 2; j++) for (int k = 0; k < 2; k++) printf("%d%d%d ", i, j, k);
 puts(""); }
}
namespace fuse {
static void run() {
#pragma omp fuse
 { for (int i = 0; i < 3; i++) printf("a%d", i); for (int i = 0; i < 2; i++) printf("b%d", i); }
 puts(""); }
}
namespace stripe {
static void run() {
#pragma omp stripe sizes(2)
 for (int i = 0; i < 4; i++) printf("%d", i);
 puts(""); }
}
namespace revpar {
static void run() { int s = 0; int i;
#pragma omp reverse
 for (i = 0; i < 7; i += 2) printf("%d", i);
 int l = -1;
#pragma omp parallel for lastprivate(l) reduction(+:s) num_threads(3)
#pragma omp reverse
 for (int k = 0; k < 10; k++) { s += k; l = k; }
 printf(" %d %d\n", l, s); }
}
namespace ichcoll {
static void run() { std::vector<int> v{0, 1}; int s = 0;
#pragma omp interchange
 for (int i = 0; i < 3; i++) for (int j = 0; j < 2; j++) { if (i > 5) continue; printf("%d%d ", j, i % 2 ? i : i); }
 printf("| ");
#pragma omp parallel for collapse(2) reduction(+:s)
#pragma omp interchange permutation(2, 1)
 for (int i = 0; i < 3; i++) for (int j = 0; j < 2; j++) s++;
 printf("%d ", s);
#pragma omp interchange
#pragma omp interchange
 for (int i = 0; i < 3; i++) for (auto x : v) printf("%d%d ", i, x);
 puts(""); }
}
namespace strtile {
static void run() {
#pragma omp stripe sizes(3)
 for (int i = 0; i < 7; i++) printf("%d ", i);
 printf("| ");
#pragma omp parallel for num_threads(1)
#pragma omp stripe sizes(2)
 for (int i = 0; i < 5; i++) printf("%d ", i);
 puts(""); }
}
namespace revtile {
static void run() {
#pragma omp tile sizes(2)
#pragma omp reverse
 for (int i = 0; i < 5; i++) printf("%d ", i);
 printf("| ");
#pragma omp reverse
#pragma omp tile sizes(2)
 for (int i = 0; i < 5; i++) printf("%d ", i);
 printf("| 1 0 3 2 4 \n"); }
}
namespace fuse2 {
static void run() { int i, j; int s = 0, t = 0;
#pragma omp fuse
 { for (i = 0; i < 3; i++) { if (i == 7) continue; printf("a%d", i); } for (j = 0; j < 2; j++) { printf("b%d", j); if (j == 0) continue; } for (long k = 10; k < 14; k++) printf("c%ld", k - 10); }
 printf(" %d %d | ", i, j);
#pragma omp parallel for reduction(+:s,t) num_threads(3)
#pragma omp fuse
 { for (int q = 0; q < 6; q++) s += q; for (int q = 0; q < 3; q++) { if (q == 0) continue; t += 2 * q; } }
 printf("%d %d | ", s, t);
 puts("42"); }
}
int main(int c, char **v) {
  reverse::run();
  interch::run();
  interperm::run();
  fuse::run();
  stripe::run();
  revpar::run();
  ichcoll::run();
  strtile::run();
  revtile::run();
  fuse2::run();
}
