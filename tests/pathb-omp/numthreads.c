/* num_threads(A, B): A threads here, B in the regions within. */
#include <stdio.h>
#include <omp.h>
int main(void) { int n = 0, m = 0, d = 0; omp_set_max_active_levels(3);
#pragma omp parallel num_threads(2, 3) reduction(+ : n, m, d)
 {
#pragma omp parallel reduction(+ : n, m, d)
  { n++;
#pragma omp parallel reduction(+ : m, d)
   { m++; d += omp_get_max_threads() > 0; }
  }
 }
 printf("%d %d %d\n", n, m, d); }
