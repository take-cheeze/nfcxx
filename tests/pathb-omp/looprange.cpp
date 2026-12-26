// fuse with looprange: the loops that it leaves out run before and after, in order.
#include <stdio.h>
#include <omp.h>
int main() { int i, j;
#pragma omp fuse looprange(2, 2)
 { for (i = 0; i < 1; i++) printf("x"); for (i = 0; i < 2; i++) printf("a%d", i); for (j = 0; j < 2; j++) printf("b%d", j); for (int k = 0; k < 2; k++) printf("c%d", k); for (int k = 0; k < 1; k++) printf("y"); }
 printf(" %d %d | x ", i, j);
#pragma omp fuse looprange(3, 1)
 { for (i = 0; i < 2; i++) printf("a%d", i); for (j = 0; j < 2; j++) printf("b%d", j); for (int k = 0; k < 2; k++) printf(" c%d" + (k > 0), k); }
 puts(""); int s = 0;
#pragma omp parallel for reduction(+ : s) num_threads(3)
#pragma omp fuse looprange(1, 2)
 { for (int a = 0; a < 5; a++) s += a; for (int b = 0; b < 9; b++) s += 100; }
 printf("%d\n", s); }
