// apply on the loop transformations of OpenMP 6.0, and split: the order that the iterations run in.
#include <cstdio>
#include <omp.h>
template <class T> void tm(T n) {
#pragma omp tile sizes(n) apply(grid: reverse) apply(intratile: reverse)
 for (T i = 0; i < 7; i++) printf("%d ", (int)i);
 puts("| template");
#pragma omp split counts(n, omp_fill) apply(split(2): reverse)
 for (T i = 0; i < 7; i++) printf("%d ", (int)i);
 puts("| template split"); }
int main() { int n = 3, i, j;
#pragma omp tile sizes(3) apply(grid: reverse)
 for (i = 0; i < 8; i++) printf("%d ", i);
 printf("| tile grid %d\n", i);
#pragma omp tile sizes(3) apply(intratile: reverse)
 for (i = 0; i < 8; i++) printf("%d ", i);
 puts("| tile intratile");
#pragma omp tile sizes(2, 2) apply(grid: nothing, reverse) apply(intratile(2): reverse)
 for (i = 0; i < 4; i++) for (j = 0; j < 3; j++) printf("%d%d ", i, j);
 puts("| tile 2");
#pragma omp tile sizes(2, 2) apply(grid: interchange, reverse)
 for (i = 0; i < 4; i++) for (j = 0; j < 3; j++) printf("%d%d ", i, j);
 puts("| tile interchange");
#pragma omp stripe sizes(n) apply(offsets: reverse)
 for (i = 0; i < 8; i++) printf("%d ", i);
 puts("| stripe offsets");
#pragma omp stripe sizes(n) apply(grid: reverse)
 for (i = 0; i < 8; i++) printf("%d ", i);
 puts("| stripe grid");
#pragma omp unroll partial(2) apply(reverse)
 for (i = 0; i < 7; i++) printf("%d ", i);
 puts("| unroll");
#pragma omp unroll partial(2) apply(unrolled: tile sizes(n - 1) apply(grid: reverse))
 for (i = 0; i < 9; i++) printf("%d ", i);
 puts("| unroll tile");
#pragma omp reverse apply(reversed: reverse)
 for (i = 0; i < 5; i++) printf("%d ", i);
 puts("| reverse twice");
#pragma omp interchange apply(reverse, nothing)
 for (i = 0; i < 3; i++) for (j = 0; j < 2; j++) printf("%d%d ", i, j);
 puts("| interchange");
#pragma omp fuse apply(fused: reverse)
 { for (i = 0; i < 3; i++) printf("a%d ", i); for (j = 0; j < 2; j++) printf("b%d ", j); }
 puts("| fuse");
#pragma omp fuse looprange(1, 2) apply(reverse)
 { for (i = 0; i < 2; i++) printf("a%d ", i); for (j = 0; j < 2; j++) printf("b%d ", j); for (j = 0; j < 2; j++) printf("c%d ", j); }
 puts("| fuse looprange");
#pragma omp split counts(2, omp_fill, n)
 for (i = 0; i < 9; i++) printf("%d ", i);
 printf("| split %d\n", i);
#pragma omp split counts(2, omp_fill, n) apply(split: reverse, nothing, reverse)
 for (i = 0; i < 9; i++) printf("%d ", i);
 puts("| split apply");
#pragma omp split counts(2, omp_fill, n) apply(split(2, 3): reverse, reverse)
 for (i = 0; i < 4; i++) printf("%d ", i);
 puts("| split short");
 tm(3); tm(2L);
#pragma omp parallel for ordered num_threads(3) schedule(static, 1)
 for (i = 0; i < 3; i++) {
#pragma omp ordered
 printf("%d ", i); }
 puts("");
 int at[4][4] = {}, k = 0;
#pragma omp parallel for collapse(2) num_threads(1)
#pragma omp tile sizes(2, 3) apply(grid: nothing, reverse) apply(intratile: reverse)
 for (int a = 0; a < 4; a++) for (int b = 0; b < 4; b++) at[a][b] = k++;
 for (auto &r : at) for (int v : r) printf("%d ", v);
 puts("| collapse");
 long s = 0;
#pragma omp parallel for reduction(+ : s) num_threads(4) schedule(dynamic)
#pragma omp stripe sizes(5) apply(offsets: reverse) apply(grid: reverse)
 for (int a = 0; a < 1003; a++) s = s + a * a;
 printf("%ld\n", s); s = 0;
#pragma omp parallel num_threads(4)
#pragma omp single
#pragma omp taskloop reduction(+ : s) grainsize(3)
#pragma omp tile sizes(7) apply(grid: reverse) apply(intratile: reverse)
 for (int a = 0; a < 1003; a++) s = s + a * a;
 printf("%ld\n", s); }
