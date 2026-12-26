// The compound directives of OpenMP 6.0: any construct with the next one directly in it, and where their clauses go.
#include <omp.h>
#include <cstdio>

struct Counted {
  int v;
  static int copies;
  Counted(int x) : v(x) {}
  Counted(const Counted &o) : v(o.v) {
#pragma omp atomic
    copies++;
  }
};
int Counted::copies;

struct Holder {
  int m = 4, seen = 0;
  void run() {
#pragma omp parallel single firstprivate(m) num_threads(3)
    { m += 3; seen = m; }
  }
};

template <class T> T total(const T *a, int n) {
  T s = 0;
#pragma omp parallel single taskloop reduction(+ : s) num_threads(3) grainsize(2)
  for (int i = 0; i < n; i++) s += a[i];
  return s;
}

int main() {
  omp_set_dynamic(0);
  int n = 0, s = 0, last = 0, x = 5, y = 0, z = 0, team = 0;
  int a[12];
  for (int i = 0; i < 12; i++) a[i] = i;

#pragma omp parallel single num_threads(4)
  { n++; team = omp_get_num_threads(); }
  std::printf("single %d %d\n", n, team);

#pragma omp parallel single num_threads(4) reduction(+ : s) private(x) nowait
  { x = 2; s += x; }
  std::printf("single reduction %d %d\n", s, x);

#pragma omp parallel scope num_threads(3) reduction(+ : n)
  n += 10;
  std::printf("scope %d\n", n);

  s = 0;
#pragma omp parallel task num_threads(3) shared(s) firstprivate(x)
  {
    x++;
#pragma omp atomic
    s += x;
  }
  std::printf("task %d %d\n", s, x);

  s = 0;
#pragma omp parallel masked task num_threads(3) filter(1) shared(s)
  s += 7;
  std::printf("masked task %d\n", s);

  s = 0;
#pragma omp parallel single taskloop simd num_threads(3) reduction(+ : s) lastprivate(last) firstprivate(x) collapse(2) num_tasks(3)
  for (int i = 0; i < 4; i++)
    for (int j = 0; j < 3; j++) { s += i * 10 + j + x; last = i * 10 + j; }
  std::printf("taskloop simd %d %d\n", s, last);

  s = last = 0;
#pragma omp parallel taskloop num_threads(1) reduction(+ : s) lastprivate(last)
  for (int i = 0; i < 12; i++) { s += a[i]; last = a[i]; }
  std::printf("parallel taskloop %d %d\n", s, last);

  s = 0;
#pragma omp teams parallel for num_teams(1) num_threads(3) reduction(+ : s) lastprivate(last) schedule(static, 1)
  for (int i = 0; i < 10; i++) { s += a[i]; last = 3 * i; }
  std::printf("teams parallel for %d %d\n", s, last);

  int teams = 0;
#pragma omp teams parallel num_teams(2) num_threads(teams + 2) reduction(+ : teams)
  teams++;
  std::printf("teams parallel %d\n", teams);
  teams = 0;
#pragma omp teams num_teams(3) if(x == 0) reduction(+ : teams)
  teams++;
  std::printf("teams if %d\n", teams);

  s = 0;
#pragma omp target teams parallel for num_teams(1) reduction(+ : s) map(to : a) firstprivate(x)
  for (int i = 0; i < 12; i++) s += a[i] * x;
  std::printf("target teams parallel for %d\n", s);

#pragma omp target parallel single map(tofrom : y) num_threads(2)
  y += 6;
#pragma omp target task map(tofrom : z) shared(z) depend(out : z)
  z += 6;
#pragma omp taskwait
  std::printf("target %d %d\n", y, z);

  // each clause goes to one part when it names it
  y = 0;
#pragma omp parallel single task if(task : x == 0) num_threads(parallel : 3) firstprivate(task : x) shared(y)
  { x += 10; y = x + omp_in_final(); }
  std::printf("named %d %d\n", y, x);

  // default(none): the variables that the inner part copies are shared in the outer one
  y = 0;
#pragma omp parallel single task default(none) firstprivate(x) shared(y) num_threads(2)
  y = x;
  std::printf("default %d\n", y);

  // the copies: one for the `single`, and one for the task
  Counted c(8);
#pragma omp parallel single task firstprivate(c) shared(y) num_threads(4)
  y = c.v;
  std::printf("copies %d %d\n", y, Counted::copies >= 2 && Counted::copies <= 3);

  int k = 0;
#pragma omp parallel single copyprivate(k) num_threads(3) private(k) reduction(+ : y)
  k = 5;
  std::printf("copyprivate %d\n", k);

  int seen = 0;
#pragma omp parallel num_threads(4)
#pragma omp single
#pragma omp task depend(out : seen) shared(seen)
  seen = 1;
#pragma omp single task shared(seen)
  seen += 1;
#pragma omp taskwait
  std::printf("single task %d\n", seen);

  int r[4] = {1, 2, 3, 4};
#pragma omp parallel single reduction(+ : r[0 : 4]) num_threads(2)
  r[1] += 5;
#pragma omp metadirective when(user = {condition(r[1] == 7)} : parallel single num_threads(2)) otherwise(single)
  r[2] += omp_get_num_threads();
#pragma omp parallel single task private(s) allocate(s) shared(r)
  { s = 6; r[3] += s; }
  std::printf("array %d %d %d %d\n", r[0], r[1], r[2], r[3]);

  Holder h;
  h.run();
  std::printf("member %d %d\n", h.m, h.seen);
  double d[5] = {0.5, 1, 1.5, 2, 2.5};
  std::printf("template %d %g\n", total(a, 12), total(d, 5));
}
