// declare variant: a call calls the variant whose selector matches where the call is.
#include <stdio.h>
#include <omp.h>
static int in_parallel(int x) { return x + 1000; }
static int in_for(int x) { return x + 2000; }
static int on_host(int x) { return x + 1; }
static int never(int x) { return x - 99999; }
static int scored(int x) { return x + 7; }
#pragma omp declare variant(in_parallel) match(construct = {parallel})
#pragma omp declare variant(in_for) match(construct = {parallel, for})
#pragma omp declare variant(never) match(device = {kind(gpu)})
int base(int x) { return x; }
#pragma omp declare variant(on_host) match(device = {kind(host)})
#pragma omp declare variant(scored) match(implementation = {vendor(score(50): gnu)}, device = {kind(cpu)})
#pragma omp declare variant(never) match(user = {condition(0)})
int other(int x);
int other(int x) { return x - 1; }
static int called(void) { return base(5); }      // not in a construct here
int main(void) {
  int a = base(1), b = 0, c = 0, d = other(1), e = 0, i;
  int (*p)(int) = base;
#pragma omp parallel num_threads(2) reduction(+ : b)
  {
    b += base(1) + called();
  }
#pragma omp parallel for num_threads(2) reduction(+ : c)
  for (i = 0; i < 4; i++) c += base(i);
#pragma omp parallel num_threads(2)
  {
#pragma omp for reduction(+ : e)
    for (i = 0; i < 4; i++) e += base(i) + p(1);
  }
#pragma omp for
  for (i = 0; i < 2; i++) e += base(i);
  printf("%d %d %d %d %d\n", a, b, c, d, e);
  return 0;
}
