// Bit-fields in copyprivate, lastprivate(conditional:), and the clauses of taskloop, target and the reductions of tasks. The expected output is by
// hand: gcc 13 stops on some of these, and for others changes the wrong object.
#include <cstdio>
template <class T> struct S {
  T z : 3;
  T a : 12;
  T c : 5;
  int b;
  void set() { z = 1; a = 5; c = 2; b = 7; }
  void show(const char *what) { printf("%s %d %d %d %d\n", what, (int)z, (int)a, (int)c, b); set(); }
  void once() {      // each thread has an object of its own
#pragma omp single copyprivate(a, c)
    {
      a = 1234;
      c = 9;
    }
  }
  void run() {
    set();
    int bad = 0;
#pragma omp parallel num_threads(3) firstprivate(a) reduction(+ : bad)
    {
#pragma omp single copyprivate(a)
      a = 2047;
      bad += a != 2047;
    }
    b += bad;
    show("copyprivate");
#pragma omp parallel for lastprivate(conditional : a) num_threads(3)
    for (int i = 0; i < 90; i++)
      if (i < 61) a = i;
    show("conditional");
#pragma omp parallel num_threads(3)
#pragma omp single
#pragma omp taskloop lastprivate(a) num_tasks(4)
    for (int i = 0; i < 90; i++) a = i;
    show("taskloop lastprivate");
#pragma omp parallel num_threads(3)
#pragma omp single
#pragma omp taskloop firstprivate(a) lastprivate(a) num_tasks(9)
    for (int i = 0; i < 9; i++) a += i;
    show("taskloop both");
#pragma omp parallel num_threads(3)
#pragma omp single
#pragma omp taskloop reduction(+ : a, c) num_tasks(9)
    for (int i = 0; i < 9; i++) {
      a += i;
      c += i == 3;
    }
    show("taskloop reduction");
#pragma omp parallel num_threads(3)
#pragma omp single
#pragma omp taskloop simd linear(a : 2) num_tasks(3)
    for (int i = 0; i < 9; i++) a += 2;
    show("taskloop simd linear");
#pragma omp parallel num_threads(3) reduction(task, + : a)
#pragma omp single
    for (int i = 0; i < 9; i++)
#pragma omp task in_reduction(+ : a)
      a += i;
    show("reduction(task)");
#pragma omp parallel num_threads(3)
#pragma omp single
#pragma omp taskgroup task_reduction(+ : a) task_reduction(max : c)
    for (int i = 0; i < 9; i++)
#pragma omp task in_reduction(+ : a) in_reduction(max : c)
    {
      a += i;
      if (c < i) c = i;
#pragma omp task in_reduction(+ : a)
      a += 100;
#pragma omp taskwait
    }
    show("taskgroup");
#pragma omp parallel num_threads(2) firstprivate(a)      // a group that reduces a thread's copy
    {
#pragma omp taskgroup task_reduction(+ : a)
      for (int i = 0; i < 4; i++)
#pragma omp task in_reduction(+ : a)
        a += i;
#pragma omp critical
      b += (int)a;
    }
    show("group of a copy");
#pragma omp parallel num_threads(2)      // (outside of a region libgomp 13 can hang in a later one, with gcc too)
#pragma omp single
#pragma omp taskgroup task_reduction(+ : a)
    {
#pragma omp taskgroup task_reduction(+ : a)
#pragma omp task in_reduction(+ : a)
      a += 10;
#pragma omp task in_reduction(+ : a)
      a += 20;
    }
    show("two groups");
#pragma omp parallel num_threads(2)
#pragma omp single
#pragma omp taskgroup task_reduction(+ : a)
#pragma omp target in_reduction(+ : a) map(tofrom : b)
    {
      a += 30;
      b++;
    }
    show("target in_reduction");
#pragma omp target firstprivate(a) map(tofrom : b)
    {
      a++;
      b = (int)a;
    }
    show("target firstprivate");
#pragma omp target private(a) map(tofrom : b)
    {
      a = 5000;
      b = (int)a;
    }
    show("target private");
#pragma omp target teams distribute parallel for reduction(+ : a) num_teams(2)
    for (int i = 0; i < 9; i++) a += i;
    show("target reduction");
#pragma omp parallel num_threads(3)
    {
      S mine;
      mine.set();
      mine.once();
#pragma omp critical
      b += mine.a == 1234 && mine.c == 9 && mine.z == 1;
    }
    show("orphaned copyprivate");
  }
};
int main() {
  S<int>().run();
  S<unsigned>().run();
  S<long>().run();
}
