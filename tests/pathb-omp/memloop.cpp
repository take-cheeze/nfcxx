// loops over members of the object, iterators without `operator+`, arrays of variable length as first values, tasks with objects that cannot be copied
#include <cstdio>
struct V { V () {} virtual ~V () {} int t; };
struct R { int r; };
template <int N> struct A : R, virtual V {
  int a; long q; int *p; int d[40];
  void run () {
    a = 77; t = 5; r = 1; q = 0;
#pragma omp parallel for num_threads (4)
    for (a = 0; a < 40; a++) d[a] = a;
    printf ("%d\n", a);
#pragma omp parallel for num_threads (4) lastprivate (t) reduction (+ : q)
    for (V::t = 0; t < 40; t += N) q += d[t];
    printf ("%d %ld\n", t, q);
#pragma omp parallel for num_threads (4) lastprivate (p)
    for (p = d; p < d + 40; p++) *p += 1;
    printf ("%d %d\n", (int) (p - d), d[39]);
#pragma omp simd collapse (2)
    for (R::r = 0; r < 7; r += 2) for (a = 0; a < 8; a++) d[(r << 2) | a] = 9;
    printf ("%d %d %d\n", a, r, d[31]);
    t = 60;
#pragma omp parallel num_threads (3)
#pragma omp single
#pragma omp taskloop simd
    for (t = 0; V::t < 40; V::t += 3) d[t] = t;
    printf ("%d %d\n", V::t, d[39]);
#pragma omp parallel num_threads (3) private (r)
#pragma omp for schedule (dynamic, 2)
    for (r = 20; r > 0; --r) d[r] = 100 - r;
    printf ("%d %d %d\n", r, d[1], d[20]);
  }
};
struct I {
  typedef long difference_type;
  static I at (long p) { I r; r.pos = p; return r; }
  I &operator++ () { ++pos; return *this; }
  I &operator+= (long n) { pos += n; return *this; }
  long operator* () const { return pos; }
  friend bool operator< (const I &a, const I &b) { return a.pos < b.pos; }
  friend long operator- (const I &a, const I &b) { return a.pos - b.pos; }
  long pos;
};
struct No { int n; No () : n (3) {} No (const No &) = delete; ~No () {} int get () { return n; } };
struct Yes { int n; Yes () : n (4) {} Yes (const Yes &o) : n (o.n + 10) {} ~Yes () { n = -1; } };
void vla (int n)
{
  char a[2 * n], *p; int s = 0;
#pragma omp parallel for num_threads (4)
  for (p = a; p < a + sizeof (a); p++) *p = 1;
#pragma omp parallel for num_threads (4) reduction (+ : s)
  for (int i = 0; i < 2 * n; i++) s += a[i];
  printf ("%d\n", s);
}
int main ()
{
  A<3> x; x.run ();
  long s = 0;
#pragma omp parallel for num_threads (4) collapse (2) reduction (+ : s)
  for (I i = I::at (2); i < I::at (9); i += 2) for (auto j = I::at (0); j < I::at (5); ++j) s += *i * 10 + *j;
  printf ("%ld\n", s);
  vla (50);
  No no; int got = 0, two = 0;
#pragma omp task default (shared)
  got = no.get ();
#pragma omp taskwait
  Yes yes;
#pragma omp parallel num_threads (4) private (yes)
#pragma omp task shared (two)
  {
#pragma omp atomic
    two += yes.n;
  }
  printf ("%d %d\n", got, two);
}
