/* default(private) and default(firstprivate) with arrays of variable length, and on tasks */
#include <stdio.h>
static void f(int n) { int b[n]; b[1] = 6; int s = 0;
#pragma omp parallel default(firstprivate) shared(s) num_threads(1)
 s = b[1];
 printf("%d\n", s);
#pragma omp parallel default(private) shared(s) num_threads(1)
 { b[1] = 7; s = b[1]; }
 printf("%d %d\n", s, b[1]);
#pragma omp taskloop default(private) shared(s)
 for (int i = 0; i < 1; i++) { b[1] = 8; s = b[1]; }
 printf("%d %d\n", s, b[1]); }
int main(void) { f(4); }
