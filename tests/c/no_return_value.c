/* EXPECT: 0 */
/* A function with a value can end without one in C, as long as the caller does not use it (C11 6.9.1p12). */
#include <complex.h>
struct small { int a; };
struct big { long a[9]; };
static int g;
int f_int(int m) { g += m; }
long f_early(int m) { if (m > 0) return m; g += 1; }
double f_double(int m) { g += m; }
long double f_ld(int m) { g += m; }
void *f_ptr(int m) { g += m; }
_Bool f_bool(int m) { g += m; }
__int128 f_i128(int m) { g += m; }
double _Complex f_cx(int m) { g += m; }
struct small f_small(int m) { g += m; }
struct big f_big(int m) { g += m; }
int f_loop(int m) { while (m-- > 0) { if (m == 2) goto out; g++; } out:; }
int main(void) {
  int (*volatile p)(int) = f_int;
  f_int(1); p(2); f_early(-1); f_double(4); f_ld(5); f_ptr(6); f_bool(7); f_i128(8); f_cx(9); f_small(10); f_big(11); f_loop(5);
  return g == 1 + 2 + 1 + 4 + 5 + 6 + 7 + 8 + 9 + 10 + 11 + 2 && f_early(3) == 3 ? 0 : 1;
}
