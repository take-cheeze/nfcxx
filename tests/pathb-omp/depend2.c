#define _DEFAULT_SOURCE
#include <stdio.h>
#include <omp.h>
#include <unistd.h>
int main(void) {
  int x = 0, y = 0, z = 0, a[4] = { 0 }, r[4] = { 0 }, i, seen = 0, inside = 0, bad = 0; omp_depend_t o, o2;
#pragma omp parallel num_threads(4)
#pragma omp single
  {
#pragma omp task depend(out: x) shared(x)
    { usleep(2000); x = 1; }
    for (i = 0; i < 8; i++) {
#pragma omp task depend(mutexinoutset: y) depend(in: x) shared(x, y, inside, bad) firstprivate(i)
      { int n;
#pragma omp atomic capture
        n = ++inside;
        if (n != 1) bad++;
        y += x * i;
#pragma omp atomic
        inside--;
      }
    }
#pragma omp task depend(in: y) shared(y, seen)
    seen = y;
    for (i = 0; i < 4; i++)
#pragma omp task depend(inoutset: z) shared(r) firstprivate(i)
    { usleep(500); r[i] = i + 1; }
#pragma omp task depend(in: z) shared(r, z)
    z = r[0] + r[1] + r[2] + r[3];
#pragma omp taskwait
    printf("%d %d %d %d\n", x, seen, z, bad);
#pragma omp depobj(o) depend(out: a[1])
#pragma omp depobj(o2) depend(inout: a[2])
#pragma omp task depend(depobj: o) shared(a)
    { usleep(2000); a[1] = 5; }
#pragma omp depobj(o2) update(in)
#pragma omp depobj(o) update(in)
#pragma omp task depend(depobj: o, o2) depend(out: a[3]) shared(a)
    a[3] = a[1] + 1;
#pragma omp task depend(inoutset: a[3], a[0]) depend(in: a[1:2]) shared(a)
    a[0] = a[3] + 1;
#pragma omp taskwait depend(inout: a[0]) nowait
#pragma omp taskwait depend(in: a[0])
    printf("%d %d %d\n", a[0], a[1], a[3]);
#pragma omp depobj(o) destroy
#pragma omp depobj(o2) destroy
#pragma omp task shared(a) depend(out: a[0])
    { usleep(2000); a[0] = 100; }
#pragma omp task shared(a) depend(out: omp_all_memory)
    a[1] = a[0] + 1;
#pragma omp task shared(a) depend(in: a[2])
    a[2] = a[1] + 1;
  }
  printf("%d %d %d\n", a[0], a[1], a[2]);
  return 0;
}
