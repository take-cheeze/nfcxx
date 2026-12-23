/* tasks: recursion, captured values, dependences, taskgroup, nested tasks, clauses */
#include <omp.h>
#include <stdio.h>
#include <stdlib.h>
struct node { struct node *l, *r; int v; };
static int fib(int n)
{
  int a, b;
  if (n < 2) return n;
#pragma omp task shared(a) if (n > 8)
  a = fib(n - 1);
#pragma omp task shared(b) final(n < 5) mergeable
  b = fib(n - 2);
#pragma omp taskwait
  return a + b;
}
static struct node *make(int d, int *k)
{
  struct node *n;
  if (d == 0) return NULL;
  n = malloc(sizeof *n);
  n->v = (*k)++;
  n->l = make(d - 1, k);
  n->r = make(d - 1, k);
  return n;
}
static void walk(struct node *n, long *sum)
{
  if (n->l)
#pragma omp task
    walk(n->l, sum);
  if (n->r)
#pragma omp task untied
    walk(n->r, sum);
#pragma omp atomic
  *sum += n->v;
}
static void drop(struct node *n)
{
  if (n == NULL) return;
  drop(n->l);
  drop(n->r);
  free(n);
}
int main(void)
{
  int r = 0, k = 1, i, order[5] = { 0 }, x = 0, big[50], got = 0;
  long sum = 0;
  struct node *t = make(10, &k);
  omp_set_num_threads(4);
#pragma omp parallel
#pragma omp single
  r = fib(20);
  printf("fib %d\n", r);
#pragma omp parallel
#pragma omp master
  walk(t, &sum);
  printf("walk %ld\n", sum);
  drop(t);
  for (i = 0; i < 50; i++) big[i] = i;
#pragma omp parallel private(i) shared(got)
#pragma omp single nowait
  {
    int local = 5;
    for (i = 0; i < 50; i++) {
      int sq = i * i;
#pragma omp task firstprivate(big)
      {
        int inner = big[i] + sq + local;
        big[i] = -1;
#pragma omp task
        {
#pragma omp atomic
          got += inner;
        }
      }
    }
    local = 0;
  }
  printf("captured %d %d\n", got, big[7]);
#pragma omp parallel
#pragma omp single
  {
#pragma omp task depend(out: x) shared(x)
    x = 1;
#pragma omp task depend(in: x) depend(out: order[1]) shared(x, order)
    order[1] = x + 1;
#pragma omp task depend(in: x, order[1]) depend(inout: order[i - i + 2]) shared(x, order) priority(3)
    order[2] = order[1] * 10 + x;
#pragma omp task depend(inout: x, order[2]) shared(x, order)
    { x = 50; order[3] = order[2] + x; }
  }
  printf("depend %d %d %d %d\n", x, order[1], order[2], order[3]);
#pragma omp parallel num_threads(3)
#pragma omp single
  {
    int done = 0;
#pragma omp taskgroup
    {
      for (int q = 0; q < 10; q++)
#pragma omp task shared(done) default(none) firstprivate(q)
      {
#pragma omp task shared(done) firstprivate(q)
        {
#pragma omp taskyield
#pragma omp atomic
          done += q;
        }
      }
    }
    printf("taskgroup %d\n", done);
  }
  return 0;
}
