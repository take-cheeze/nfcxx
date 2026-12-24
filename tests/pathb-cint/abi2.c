#include "abi.h"
#include <stdio.h>
#define P(e) do { __typeof__(e) v = (e); printf("%lld %lld\n", (long long)__real v, (long long)__imag v); } while (0)
int main(void) { struct S s = {5 - 6i, 250 + 3i}; struct L l = {70000000000 + 9il, 4}; cuc u = 200 + 9i; cl w = 5000000000 - 3il; cs h = -300 + 4i;
  P(f1(1 + 2i, 3, w, 2.5, u, h, -w, 8 - 1i, w, 9 + 8i)); P(f2(w, -3 + 1i)); P(f3(u)); P(f4(h, s)); struct S t = f5(s, 1i); P(t.a); P(t.b); struct L m = f6(l); P(m.a); printf("%d\n", m.k);
  P(fv(3, 1 + 1i, w, u, 2 + 2i, w, u, -3i, w, u)); P(f7(100 - 3i, 5 + 100i)); return 0; }
