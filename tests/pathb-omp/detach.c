// detach(EVENT): the task ends when its body has ended and the event is fulfilled, by whoever does it
#include <omp.h>
#include <stdio.h>
int main(void)
{
  int a = 0, b = 0, c = 0, big[40], i;
  omp_event_handle_t out = (omp_event_handle_t)0;
  for (i = 0; i < 40; i++) big[i] = i;
#pragma omp parallel num_threads(4)
#pragma omp single
  {
    omp_event_handle_t e, f, g;
#pragma omp task detach(e) depend(out: a)
    a = 1;
#pragma omp task depend(in: a) depend(out: b) shared(b)      // not before e is fulfilled
    b = a + c;
#pragma omp task shared(c)
    {
#pragma omp atomic write
      c = 10;
      omp_fulfill_event(e);
    }
#pragma omp taskwait
#pragma omp task detach(f) firstprivate(big) shared(out)      // the task sees its own event, and its data is where it should be
    {
      int s = 0, k;
      for (k = 0; k < 40; k++) s += big[k];
      out = f;
      printf("%d\n", s);
      omp_fulfill_event(f);
    }
#pragma omp taskwait
    printf("%d %d\n", a, b);
#pragma omp task detach(g) if(0)
    omp_fulfill_event(g);
#pragma omp taskwait
    printf("%d\n", out == f);
  }
  return 0;
}
