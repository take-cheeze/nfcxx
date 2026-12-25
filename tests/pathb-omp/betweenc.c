/* the same in C */
#include <stdio.h>
int main(void) { int i, j, n = 0, a = 0; int m[4][6] = {{0}}; int lin = 0;
#pragma omp parallel for collapse(2) reduction(+:n) num_threads(4) schedule(static, 6)
 for (i = 0; i < 4; i++) { int k = i, q[k + 1]; q[k] = 1; for (j = 0; j < 6; ++j) { n += q[k]; m[i][j] = k; } }
 for (i = 0; i < 4; i++) for (j = 0; j < 6; j++) a += m[i][j] == i;
#pragma omp simd collapse(2)
 for (i = 0; i < 3; i++) { int z = 1; for (j = 0; j < 4; j++) lin += z; }
 printf("%d %d %d %d |", n, a / 4, a == 24, lin);
#pragma omp reverse
 for (i = 0; i < 4; i++) printf(" %d", i);
 printf(" |");
#pragma omp unroll partial(2)
#pragma omp stripe sizes(2)
 for (i = 0; i < 4; i++) printf(" %d", i);
#pragma omp fuse
 { for (i = 0; i < 4; i++) ; for (j = 0; j < 2; j++) ; }
 printf(" | %d %d\n", i, j); return 0; }
