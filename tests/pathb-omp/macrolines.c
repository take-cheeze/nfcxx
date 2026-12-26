/* Directives that a macro makes are all at one place; one whose text the front end changes was lost. */
#include <stdio.h>
#define P(str) _Pragma (#str)
#define COUNT(clauses...) \
  P (omp for clauses) \
  for (i = 0; i < 8; i++) { P (omp atomic) n++; } \
  P (omp single) \
  { printf (" %d", n); n = 0; }
#define IN_ORDER(var, clauses...) \
  P (omp for ordered(1) reduction (task, +: var) clauses) \
  for (i = 1; i <= 8; i++) { \
    P (omp task in_reduction (+: var)) \
    var++; \
    P (omp ordered depend(sink: i - 1)) \
    printf (" %d", i); \
    _Pragma ("omp ordered depend(source)") \
    var++; \
  }
int main (void)
{
  int i, n = 0, a = 0, x = 0;
#pragma omp parallel num_threads(2)
  {
    COUNT ()
    COUNT (schedule (static))
    COUNT (nowait (0))
    COUNT (linear (x: step (2)))
    COUNT (reduction (original (shared), +: a))
    IN_ORDER (a, schedule (static, 1))
  }
  printf ("\n%d\n", a);
  return 0;
}
