// default(firstprivate) and default(private) with objects of classes, `_Complex` copies in C++, `declare target` and `threadprivate` at the end of a class
#include <cstdio>
#include <omp.h>
struct S { int s; static int made, gone; S () : s (42) {} S (const S &x) : s (x.s) {
#pragma omp atomic
  made++;
  } ~S () {
#pragma omp atomic
  gone++;
  } };
int S::made, S::gone;
struct TP { static int mine;
#pragma omp threadprivate (mine)
};
int TP::mine;
int g = 5;
#pragma omp declare target enter (g)
int stat () { static int n = 3;
#pragma omp declare target to (n)
  return ++n; }
template <class U> int tmpl (U u)
{
  int bad = 0;
#pragma omp parallel num_threads (4) default (firstprivate) shared (bad)
  { u.s += omp_get_thread_num (); if (u.s != 7 + omp_get_thread_num ()) bad = 1; }
  return bad * 100 + u.s;
}
int main ()
{
  S s, arr[2], named, inner; int n = 1, bad = 0;
  S &ref = arr[1];
  s.s = 113; arr[0].s = 1; ref.s = 2;
  S::made = S::gone = 0;
#pragma omp parallel num_threads (4) default (firstprivate) shared (named, bad)
  {
    S inner;
    if (s.s != 113 || arr[0].s != 1 || arr[1].s != 2 || n != 1 || inner.s != 42) bad = 1;
    s.s = omp_get_thread_num (); arr[1].s = s.s; n += s.s;
#pragma omp barrier
    if (s.s != omp_get_thread_num () || arr[1].s != s.s || n != 1 + s.s) bad = 1;
#pragma omp single
    named.s = 8;
  }
  printf ("%d %d %d %d, copies %d\n", bad, s.s, ref.s, named.s, S::made);
#pragma omp parallel num_threads (4) default (private) shared (bad)
  {
    if (s.s != 42) bad = 2;
    s.s = omp_get_thread_num () + 13;
#pragma omp barrier
    if (s.s != omp_get_thread_num () + 13) bad = 2;
  }
  printf ("%d %d %d\n", bad, s.s, S::gone);
  S seven; seven.s = 7;
  printf ("%d\n", tmpl (seven));
  _Complex double c = 3, last = 0; __imag__ c = 4;
#pragma omp parallel for num_threads (4) firstprivate (c) lastprivate (last) reduction (+ : n)
  for (int i = 0; i < 9; i++) { c += i; last = i; n += __imag__ c == 4; }
  printf ("%g %g %g %g %d\n", __real__ c, __imag__ c, __real__ last, __imag__ last, n);
#pragma omp parallel num_threads (4)
  TP::mine = omp_get_thread_num () + 1;
  int sum = 0;
#pragma omp parallel num_threads (4) reduction (+ : sum)
  sum += TP::mine;
  printf ("%d\n", sum);
#pragma omp target if (n > 100) map (tofrom : n)
  { n = stat () + g; g++; }
#pragma omp target device (omp_initial_device)
  g++;
  printf ("%d %d\n", n, g);
}
