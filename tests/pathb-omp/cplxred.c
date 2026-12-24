/* reductions of _Complex objects with the built-in operators, and one declared before the struct is complete */
#include <stdio.h>
extern void abort (void);
struct S;
void add (struct S *, struct S *);
#pragma omp declare reduction (+ : struct S : add (&omp_out, &omp_in))
struct S { int s, t[3]; };
void add (struct S *x, struct S *y) { x->s += y->s; x->t[2] += y->t[2]; }
int main (void)
{
  _Complex float f = 1, a[3] = { 1, 2, 3 };
  _Complex double d = 2, m = 1, n = 1, o = 0, p = 1, z = 0;
  struct S s = { 1, { 2, 3, 4 } };
  int i, k = 5;
  _Complex double v[k];
  __imag__ d = 1; __imag__ p = 3;
  for (i = 0; i < k; i++) v[i] = i;
#pragma omp parallel for num_threads (4) reduction (+ : f, d, s, v) reduction (* : m) reduction (+ : a[1:2])
  for (i = 0; i < 16; i++) {
    _Complex double x = i; __imag__ x = 1;
    f += x; d += x; a[1 + i % 2] += x; v[i % k] += x; s.s++; s.t[2] += i;
    if (i < 4) m *= x;
  }
#pragma omp parallel for num_threads (4) reduction (&& : n, p) reduction (|| : o, z)
  for (i = 0; i < 16; i++) { n = n && i != 7; o = o || i == 9; p = p && i < 99; z = z || i > 99; }
  printf ("%g %g, %g %g, %g %g\n", __real__ f, __imag__ f, __real__ d, __imag__ d, __real__ m, __imag__ m);
  printf ("%g %g, %g %g, %g %g\n", __real__ a[0], __imag__ a[0], __real__ a[1], __imag__ a[1], __real__ a[2], __imag__ a[2]);
  for (i = 0; i < k; i++) printf ("%g %g%s", __real__ v[i], __imag__ v[i], i + 1 < k ? ", " : "\n");
  printf ("%g %g, %g %g, %g %g, %g %g\n", __real__ n, __imag__ n, __real__ o, __imag__ o, __real__ p, __imag__ p, __real__ z, __imag__ z);
  printf ("%d %d %d %d\n", s.s, s.t[0], s.t[1], s.t[2]);
  return 0;
}
