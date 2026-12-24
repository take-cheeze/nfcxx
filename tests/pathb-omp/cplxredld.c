/* reductions of _Complex long double objects (x86-64 only: Path B refuses long double on arm64) */
#include <stdio.h>
int main (void)
{
  _Complex long double l = 0.5L, m = 1, a[2] = { 0, 1 };
  int i;
#pragma omp parallel for num_threads (4) reduction (- : l) reduction (* : m) reduction (+ : a)
  for (i = 0; i < 16; i++) {
    _Complex long double x = i; __imag__ x = 1;
    l -= x; a[i % 2] += x;
    if (i < 4) m *= x;
  }
  printf ("%Lg %Lg, %Lg %Lg, %Lg %Lg, %Lg %Lg\n", __real__ l, __imag__ l, __real__ m, __imag__ m, __real__ a[0], __imag__ a[0], __real__ a[1], __imag__ a[1]);
  return 0;
}
