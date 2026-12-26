/* OpenMP 6.0: the modifiers and arguments that any clause can have. */
#include <stdio.h>
#include <unistd.h>
#include <omp.h>
enum { NO, YES };
typedef struct { int x[4]; } S;
static int glob[2] = { 1, 2 };
#pragma omp begin declare target
static int dev[2] = { 1, 2 };
#pragma omp end declare target

/* does a thread that is done with its iteration wait for the slow one? 1 when it does not */
#define SLOW(late, t) \
  { int r_; _Pragma("omp atomic read") r_ = t; _Pragma("omp atomic") late += r_ == 0; }
static int loop_nowait(int e, int how)
{
  int late = 0, t = 0;
#pragma omp parallel num_threads(2)
  {
    int i;
    if (how == 0) {
#pragma omp for schedule(static, 1) nowait(e)
      for (i = 0; i < 2; i++) if (i == 1) { usleep(60000);
#pragma omp atomic write
        t = 1; }
    } else if (how == 1) {
#pragma omp for schedule(static, 1) nowait(NO)
      for (i = 0; i < 2; i++) if (i == 1) { usleep(60000);
#pragma omp atomic write
        t = 1; }
    } else if (how == 2) {
#pragma omp sections nowait(e)
      {
#pragma omp section
        ;
#pragma omp section
        { usleep(60000);
#pragma omp atomic write
          t = 1; }
      }
    } else if (how == 3) {
#pragma omp single nowait(e)
      { usleep(60000);
#pragma omp atomic write
        t = 1; }
    } else {
#pragma omp scope nowait(e)
      if (omp_get_thread_num() == 1) { usleep(60000);
#pragma omp atomic write
        t = 1; }
    }
    SLOW(late, t)
  }
  return late;
}
static int groups(int e)
{
  int t = 0, r = 0;
#pragma omp parallel num_threads(2)
#pragma omp single
  {
#pragma omp taskloop nogroup(e) num_tasks(taskloop: 2)
    for (int i = 0; i < 2; i++) { usleep(60000);
#pragma omp atomic
      t++; }
#pragma omp atomic read
    r = t;
  }
  return r == 2;
}
int main(void)
{
  int i, s = 0, t = 1, x = 1, a[3] = { 1, 2, 3 }, *p = a;
  S o = { { 1, 2, 3, 4 } };
#pragma omp parallel for num_threads(parallel: 4) reduction(for, +: s) schedule(for: static) private(parallel: t) collapse(for: 1)
  for (i = 0; i < 9; i++) { t = i; s += t; }
  printf("parts %d %d\n", s, t);
#pragma omp parallel for simd reduction(default, parallel for, +: s) num_threads(parallel for: 2) simdlen(simd: 4) schedule(simd: static)
  for (i = 0; i < 9; i++) s += i;
#pragma omp parallel
#pragma omp masked filter(masked: 0)
#pragma omp taskloop grainsize(taskloop, strict: 3) reduction(taskloop, +: s)
  for (i = 0; i < 9; i++) s += i;
  printf("more parts %d\n", s);
  printf("nowait");
  for (i = 0; i < 5; i++) printf(" %d", loop_nowait(0, i));
  for (i = 0; i < 5; i++) if (i != 1) printf(" %d", loop_nowait(5, i) != 0);
  printf("\nnogroup %d %d\n", groups(0), groups(2));

#pragma omp parallel default(firstprivate: aggregate) num_threads(1)
  { a[0] = 9; o.x[0] = 9; x = 5; p = a + 1; }
  printf("aggregate %d %d %d %d\n", a[0], o.x[0], x, p == a);
#pragma omp parallel default(firstprivate: scalar) num_threads(1)
  { a[1] = 9; x = 6; p = a; }
  printf("scalar %d %d %d\n", a[1], x, p == a);
#pragma omp parallel default(firstprivate: pointer) num_threads(1)
  { x = 7; p = a + 1; }
  printf("pointer %d %d\n", x, p == a);
#pragma omp parallel num_threads(1)
  {
    int y = 1, b[2] = { 1, 2 };
#pragma omp task default(shared: scalar) if(0)
    { y = 2; b[0] = 9; }
    printf("task %d %d\n", y, b[0]);
#pragma omp task default(shared: all, task) if(0) untied(task: 0) mergeable(y)
    { y = 3; b[0] = 9; }
    printf("task %d %d\n", y, b[0]);
  }

#pragma omp target defaultmap(self: scalar)
  x = 8;
#pragma omp target defaultmap(storage)
  a[2] = 8;
  printf("maps %d %d\n", x, a[2]);
#pragma omp target defaultmap(firstprivate: aggregate) defaultmap(tofrom: scalar)
  { a[2] = 1; o.x[1] = 1; x = 9; glob[0] = 5; dev[0] = 5; }
  printf("copies %d %d %d %d %d\n", a[2], o.x[1], x, glob[0], dev[0]);
#pragma omp target default(firstprivate) device_type(host) priority(2)
  { a[2] += 1; x += 1; if (a[2] != 9 || x != 10) printf("?\n"); }
#pragma omp target default(private: aggregate)
  { a[2] = 1; x = 1; }
  printf("copies %d %d\n", a[2], x);
#pragma omp target default(firstprivate) defaultmap(tofrom)
  { a[2] = 7; x = 7; }
#pragma omp target default(shared)
  { a[1] = 7; x = 1; }
  printf("maps %d %d %d\n", a[1], a[2], x);
#pragma omp target parallel defaultmap(firstprivate: aggregate) num_threads(2)
  {
#pragma omp atomic
    a[2]++;
#pragma omp barrier
    if (a[2] != 9) printf("not shared by the threads: %d\n", a[2]);
  }
#pragma omp target simd defaultmap(firstprivate)
  for (i = 0; i < 3; i++) a[i] = 0;
#pragma omp target data map(a) nogroup nowait priority(1) default(shared)
#pragma omp target enter data map(to: a) priority(3)
  printf("combined %d %d %d\n", a[0], a[1], a[2]);

#pragma omp atomic update(1) seq_cst(0) relaxed(YES) memscope(device)
  x += 2;
#pragma omp atomic read(1) memscope(atomic: all)
  t = x;
#pragma omp atomic capture(YES) write(0)
  { s = x; x = 1; }
#pragma omp flush memscope(all)
#pragma omp parallel for ordered(1) safesync num_threads(2)
  for (i = 0; i < 3; i++) {
#pragma omp ordered threads(ordered: 1) simd(0)
    printf("%d%s", i, i == 2 ? "" : " ");
  }
  printf(" ordered\natomic %d %d %d\n", t, s, x);
#pragma omp unroll full(0) partial(2)
  for (i = 0; i < 3; i++) x += i;
#pragma omp unroll full(YES)
  for (i = 0; i < 3; i++) x += i;
  printf("unroll %d\n", x);

  omp_depend_t d;
  int q = 0;
#pragma omp depobj init(inout(x): d)
#pragma omp parallel num_threads(2)
#pragma omp single
  {
#pragma omp task depend(depobj: d) shared(q)
    { usleep(30000); q = 1; }
#pragma omp task depend(inout: x) shared(q)
    q *= 10;
#pragma omp taskwait depend(in: x) nowait(x == 77)
    printf("depobj %d\n", q);
  }
#pragma omp depobj update(in: d)
#pragma omp depobj destroy(d)
  return 0;
}
