// `declare reduction`: names with a scope, one for a base of the item's class, before a class is complete, and as the last line of a class or namespace
#include <cstdio>
extern "C" int omp_get_thread_num (void);
struct A { int a; A () : a (6) {} };
struct B { int b; B () : b (5) {} };
struct G : A, B { int g; G () : g (3) {} };
struct H : G { int h; H () : h (2) {} H (const H &o) : G (o), h (o.h + 1) {} ~H () { h = -1; } };
void nine (B &x) { x.b = 9; }
#pragma omp declare reduction (+ : B : omp_out.b += omp_in.b)
#pragma omp declare reduction (* : B : omp_out.b += 2 * omp_in.b) initializer (nine (omp_priv))
struct Late;
void add (Late *, Late *);
#pragma omp declare reduction (+ : Late : add (&omp_out, &omp_in))
struct Late { int s; Late () : s (0) {} };
void add (Late *x, Late *y) { x->s += y->s; }
struct M {
  int m;
  static int sum (const int *p, int n) {
    int r = 0, q = 0;
#pragma omp parallel for reduction (plus : r) reduction (M::operator+ : q)
    for (int i = 0; i < n; i++) { r += p[i]; q++; }
    return r * 100 + q;
  }
#pragma omp declare reduction (plus : int : omp_out += omp_in)
};
namespace N {
  struct P { int p; P () : p (1) {} };
#pragma omp declare reduction (plus : P : omp_out.p += omp_in.p) initializer (omp_priv = omp_orig)
#pragma omp declare reduction (plus : int : omp_out += omp_in + 1) initializer (omp_priv = 0)
}
template <int K> struct T {
  int t; static void clear (T &x) { x.t = 0; }
  int run () {
    T x; x.t = 0; int n = 0;
#pragma omp parallel num_threads (4) reduction (join : x) reduction (T<K>::operator + : n)
    { x.t += K; n++; }
    return x.t - n * K;
  }
#pragma omp declare reduction (join : T<K> : omp_out.t += omp_in.t) initializer (clear (omp_priv))
};
int main ()
{
  G g; H h, hh[2]; int i = 0;
#pragma omp parallel num_threads (4) reduction (+ : g, i)
  { if (g.a != 6 || g.b != 5 || g.g != 3) printf ("bad g\n"); g.a = 1; g.b = 2; g.g = 4; i = 1; }
  printf ("%d %d %d %d\n", g.a, g.b, g.g, i);
#pragma omp parallel num_threads (4) reduction (* : h) reduction (+ : hh)
  { if (h.a != 6 || h.b != 9 || h.g != 3 || h.h != 2) printf ("bad h\n"); h.b = 1; h.h = 8; hh[0].b = 1; hh[1].b = 2; hh[1].h = 5; }
  printf ("%d %d %d %d, %d %d %d %d\n", h.a, h.b, h.g, h.h, hh[0].b, hh[0].h, hh[1].b, hh[1].h);
  Late l, a[6];
#pragma omp parallel for num_threads (4) reduction (+ : l, a[1:4])
  for (int k = 0; k < 40; k++) { l.s += k; a[1 + k % 4].s++; }
  printf ("%d %d %d %d\n", l.s, a[0].s, a[1].s, a[4].s);
  int v[10] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10 };
  printf ("%d\n", M::sum (v, 10));
  N::P p; int c = 0, lo = 50, one = 1;
#pragma omp parallel num_threads (4) reduction (N::plus : p, c) reduction (::N::min : lo) reduction (operator&& : one)
  { p.p++; c++; if (lo > 40) lo = 40 - omp_get_thread_num (); }
  printf ("%d %d %d %d\n", p.p, c, lo, one);
  printf ("%d %d\n", T<3> ().run (), T<5> ().run ());
}
#pragma omp declare reduction (last : int : omp_out += omp_in)
