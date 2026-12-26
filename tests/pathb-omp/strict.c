/* num_threads(strict: N) with message and severity, taskgraph, and clauses of 6.0 that change nothing here. */
#include <stdio.h>
#include <omp.h>
#include <unistd.h>
int main(void) { int s = 0, n = 0, x = 0;
 setvbuf(stdout, NULL, _IONBF, 0); dup2(1, 2);
#pragma omp parallel num_threads(strict: 3) reduction(original(shared), + : s) message("never") severity(fatal)
 s += 1;
 printf("%d\n", s);
#pragma omp parallel for num_threads(relaxed: 2) reduction(default, original(default), + : s)
 for (int i = 0; i < 10; i++) s += i;
 printf("%d\n", s);
 omp_set_dynamic(0); omp_set_max_active_levels(1);
#pragma omp parallel num_threads(2) reduction(+ : n)
 {
  const char *m = "too few";
#pragma omp master
#pragma omp parallel num_threads(strict: 2) severity(warning) message(m)
  n += omp_get_num_threads();
 }
 printf("%d\n", n);
#pragma omp parallel num_threads(strict: 2) if(0) severity(warning) message("one")
 x = omp_get_num_threads();
 printf("%d\n", x);
 int d = 0, e = 0;
#pragma omp parallel num_threads(3)
#pragma omp single
 {
#pragma omp taskgraph graph_id(3) if(1)
  {
#pragma omp task threadset(omp_pool) replayable depend(out : d) shared(d)
   d = 5;
#pragma omp task transparent(omp_not_impex) replayable(1) depend(in : d) shared(d, e)
   e = d + 1;
  }
  printf("%d %d\n", d, e);
#pragma omp taskgraph nogroup
#pragma omp task shared(d)
  d++;
#pragma omp taskwait
  printf("%d\n", d);
 }
}
