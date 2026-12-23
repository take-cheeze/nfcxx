#include <omp.h>
#include <stdio.h>
#include <stdlib.h>
int main(void) {
  int i, found = -1, n = 0, after = 0, sec = 0, done = 0, r = 0, k;
  printf("on %d\n", omp_get_cancellation());
#pragma omp parallel num_threads(4)
  {
#pragma omp for schedule(dynamic)
    for (i = 0; i < 1000000000; i++) {
      if (i == 777) {
#pragma omp atomic write
        found = i;
#pragma omp cancel for
      }
#pragma omp cancellation point for
    }
#pragma omp atomic
    after++;
#pragma omp for reduction(+: r)
    for (i = 0; i < 1000000; i++) {
#pragma omp cancel for if(i % 4 == 9)
      r++;
    }
  }
  printf("for %d after %d r %d\n", found, after, r);
  for (k = 0; k < 50; k++)
#pragma omp parallel num_threads(4)
  {
    if (omp_get_thread_num() == 2) {
#pragma omp cancel parallel
      abort();
    }
#pragma omp barrier
#pragma omp atomic
    n++;
#pragma omp barrier
  }
  printf("parallel %d\n", n);
#pragma omp parallel sections num_threads(2)
  {
#pragma omp section
    {
#pragma omp cancel sections
      sec = 100;
    }
#pragma omp section
    ;
  }
  printf("sections %d\n", sec);
#pragma omp parallel num_threads(4)
#pragma omp single
#pragma omp taskgroup
  for (i = 0; i < 1000; i++)
#pragma omp task firstprivate(i) shared(done)
  {
    if (i == 5) {
#pragma omp cancel taskgroup
    }
#pragma omp cancellation point taskgroup
#pragma omp atomic
    done++;
  }
  printf("taskgroup %d\n", done < 1000);
  return 0;
}
