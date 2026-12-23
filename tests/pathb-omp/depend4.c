// depend with iterators: the tasks wait for every element that the iterator names.
#include <stdio.h>
#include <omp.h>
int a[16], b[4][4], order[64], n;
static void note(int k) {
#pragma omp critical
  order[n++] = k;
}
int main(void) {
  int i, bad = 0, lo = 2;
  omp_depend_t d;
#pragma omp parallel num_threads(4)
#pragma omp single
  {
    for (i = 0; i < 16; i++) {
#pragma omp task depend(out: a[i]) firstprivate(i)
      { a[i] = i + 1; note(i); }
    }
#pragma omp task depend(iterator(j = 0:16), in: a[j]) shared(bad)
    {
      int k, s = 0;
      for (k = 0; k < 16; k++) s += a[k];
      if (s != 136) bad++;
      note(100);
    }
#pragma omp task depend(iterator(long j = lo:16:4, k = 3:-1:-1), inout: a[j], b[k][j / 4]) depend(in: lo)
    { a[2] += 1000; note(101); }
#pragma omp task depend(iterator(unsigned j = 0:4), mutexinoutset: b[j][0]) depend(iterator(j = 0:2), inoutset: b[1][j])
    { b[1][0]++; note(102); }
#pragma omp depobj(d) depend(in: a[2])
#pragma omp task depend(depobj: d) depend(iterator(j = 0:0), in: a[j]) shared(bad)
    { if (a[2] != 1003) bad++; note(103); }
#pragma omp depobj(d) destroy
#pragma omp taskwait depend(iterator(j = 0:4), in: b[j][0])
    if (b[1][0] != 1) bad++;
  }
  // 100 after the writers, 101 after 100, 103 after 101
  {
    int p100 = -1, p101 = -1, p103 = -1;
    for (i = 0; i < n; i++) { if (order[i] == 100) p100 = i; if (order[i] == 101) p101 = i; if (order[i] == 103) p103 = i; }
    for (i = 0; i < p100; i++) if (order[i] >= 100) bad++;
    if (p100 != 16 || p101 < p100 || p103 < p101) bad++;
  }
  printf("%d %d %d %d\n", n, a[2], b[1][0], bad);
  return 0;
}
