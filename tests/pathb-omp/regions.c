/* parallel regions: data sharing, reductions, single, master, sections, critical, atomic, threadprivate, nesting */
#include <omp.h>
#include <stdio.h>
#include <stdlib.h>
struct pt { double x, y; int n; };
static int tp = 7;
int glob = 3;
#pragma omp threadprivate(tp)
static int fsum(int n, const int *restrict v)
{
  int s = 0, i;
#pragma omp parallel for reduction(+ : s)
  for (i = 0; i < n; i++) s += v[i];
  return s;
}
static void orphan(int *count)
{
  int i;
#pragma omp for schedule(static, 2)
  for (i = 0; i < 100; i++) {
#pragma omp atomic
    ++*count;
  }
}
static double f8(double a, double b, double c, double d, double e, float f, long l, struct pt p)
{
  double r = 0;
#pragma omp parallel reduction(+:r) num_threads(4)
  r += a + b + c + d + e + f + (double)l + p.x + p.y + p.n;
  return r;
}
int main(void)
{
  int v[1000], i, n = 1000, a = 1, b = 2, arr[4] = { 1, 2, 3, 4 };
  long fac = 1, cnt = 0;
  unsigned bits = 0, all = ~0u, x = 0;
  int mn = 1 << 30, mx = -5, land = 1, lor = 0;
  double dmin = 1e300, dsum = 0;
  float fmax = -1e30f;
  struct pt p = { 1, 2, 3 };
  omp_set_dynamic(0);
  omp_set_num_threads(4);
  for (i = 0; i < n; i++) v[i] = (i * 37) % 1001 - 3;
  printf("sum %d\n", fsum(n, v));
#pragma omp parallel for reduction(min:mn, dmin) reduction(max:mx) reduction(max:fmax) reduction(+:dsum) reduction(|:bits) \
    reduction(&:all) reduction(^:x) reduction(&&:land) reduction(||:lor) reduction(-:cnt)
  for (i = 0; i < n; i++) {
    if (v[i] < mn) mn = v[i];
    if (v[i] > mx) mx = v[i];
    dmin = v[i] / 2.0 < dmin ? v[i] / 2.0 : dmin;
    fmax = v[i] * 1.5f > fmax ? v[i] * 1.5f : fmax;
    dsum += v[i] * 0.5;
    bits |= 1u << (i % 20);
    all &= ~(1u << (i % 5));
    x ^= (unsigned)v[i];
    land = land && v[i] < 2000;
    lor = lor || v[i] == 500;
    cnt -= 1;
  }
  printf("reductions %d %d %g %g %g %x %x %x %d %d %ld\n", mn, mx, dmin, fmax, dsum, bits, all, x, land, lor, cnt);
#pragma omp parallel for reduction(*:fac)
  for (i = 1; i <= 15; i++) fac *= i;
  printf("factorial %ld\n", fac);
#pragma omp parallel reduction(+:arr)
  for (i = 0, arr[0]++; omp_get_thread_num() == 0 && arr[3] < 10; ) arr[3]++;
  printf("array %d %d %d %d\n", arr[0], arr[1], arr[2], arr[3]);
  cnt = 0;
#pragma omp parallel private(a) firstprivate(b, p, arr) shared(cnt) default(none)
  {
    a = omp_get_thread_num();
    b += a; p.x += b; p.n += arr[1]; arr[1] = -1;
#pragma omp critical
    cnt += b * 1000 + (long)p.x * 10 + p.n;
#pragma omp barrier
#pragma omp critical(other)
    cnt++;
  }
  printf("private %d %d %g %d %ld\n", a, b, p.x, arr[1], cnt);
  {
    int ones = 0, masters = 0, team = 0, sec[3] = { 0, 0, 0 }, before = 0, seen = 0;
#pragma omp parallel
    {
#pragma omp single
      { ones++; team = omp_get_num_threads(); before = 1; }
#pragma omp atomic
      seen += before;
#pragma omp single nowait
      ones += 10;
#pragma omp master
      masters++;
#pragma omp sections
      {
        sec[0]++;
#pragma omp section
        { sec[1]++; }
#pragma omp section
        sec[2]++;
      }
      if (omp_get_thread_num() < 100) {
#pragma omp flush
      }
    }
    printf("single %d %d master %d sections %d %d %d seen %d\n", ones, team, masters, sec[0], sec[1], sec[2], seen);
  }
  {
    int q = 0, r = 0;
#pragma omp parallel sections num_threads(2) lastprivate(q) reduction(+:r)
    {
#pragma omp section
      { q = 1; r += 1; }
#pragma omp section
      { q = 2; r += 2; }
    }
    printf("parallel sections %d %d\n", q, r);
  }
#pragma omp parallel
  tp += omp_get_thread_num() * 10;
  {
    int s = 0;
#pragma omp parallel reduction(+:s)
    s += tp;
    printf("threadprivate %d %d\n", s, tp);
  }
  {
    int count = 0;
#pragma omp parallel
    orphan(&count);
    orphan(&count);
    printf("orphaned %d\n", count);
  }
  {
    int inner = 0, lvl = 0;
    omp_set_max_active_levels(2);
#pragma omp parallel num_threads(2) firstprivate(b)
    {
      b += omp_get_thread_num();
      int in = 0;
#pragma omp parallel num_threads(3) reduction(+:in)
      {
        in += b;
#pragma omp critical
        lvl = omp_get_level();
      }
#pragma omp atomic
      inner += in;
    }
    printf("nested %d %d\n", inner, lvl);
  }
  {
    int t = 0;
#pragma omp parallel if (n > 2000) num_threads(4)
    {
#pragma omp atomic
      t++;
    }
#pragma omp parallel if (parallel: n > 200 && !(n == 7)) num_threads(n > 100 ? 1 + 2 : 9)
    {
#pragma omp atomic
      t += 10;
    }
    printf("if %d\n", t);
  }
#pragma omp parallel private(glob)
  { glob = omp_get_thread_num();
#pragma omp parallel for num_threads(2) firstprivate(glob)
    for (i = 0; i < 4; i++) if (glob < 0 || glob > 3) abort(); }
  printf("global %d\n", glob);
  printf("f8 %g\n", f8(1, 2, 3, 4, 5, 6, 7, p));
  return 0;
}
