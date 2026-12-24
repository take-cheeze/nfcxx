// default(firstprivate) and default(private) of parallel; what a clause names, and static variables, keep their own way
#include <cstdio>
#include <omp.h>
static int st;
struct P { int a, b; };
int main()
{
  int x = 5, sum = 0, n = 4, t[3] = {1, 2, 3};
  P p = {7, 8};
  int &r = x;
#pragma omp parallel default(firstprivate) shared(sum, st) num_threads(4)
  {
    x += omp_get_thread_num();
    r += 100;
    t[1] *= 10;
    p.b += t[1];
#pragma omp atomic
    st++;
#pragma omp atomic
    sum += p.b + t[1] + n;
  }
  printf("%d %d %d %d %d\n", x, t[1], p.b, sum, st);
#pragma omp parallel default(private) shared(sum) firstprivate(n) num_threads(3)
  {
    x = omp_get_thread_num();
    p.a = x * n;
#pragma omp barrier
#pragma omp atomic
    sum += p.a + (x == omp_get_thread_num());
  }
  printf("%d %d %d\n", x, p.a, sum);
}
