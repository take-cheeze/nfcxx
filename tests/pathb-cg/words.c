// What host_image.rb writes for tables of 32-bit numbers read at computed places (image_words) and, for nfcc, for fmin and
// fmax as choices (image_min_float and the like): the values, nothing written past the n, and a NaN gives the other number.
#include "take.h"
#include <stdio.h>
#ifndef IMAGE_TAKE
#error the gathers are not there
#endif
static int same(double a, double b) { return a == b || (a != a && b != b); }
int main(void) {
  static int32_t table[1000], o[256], u[256 + 16];
  static float ftable[1000], f[256 + 16];
  int bad = 0;
  for (int i = 0; i < 1000; i++) table[i] = i * 2654435761u, ftable[i] = (float)(i - 500) / 7;
  for (int r = 0; r < 600; r++) {
    const int n = r < 4 ? 256 : r % 257; // tails too
    const int32_t *base = r == 3 ? table + 999 : table;
    const float *fbase = r == 3 ? ftable + 999 : ftable;
    for (int k = 0; k < n; k++) o[k] = r == 0 ? k : r == 1 ? 999 - k : r == 2 ? (k & 1) * 999 : r == 3 ? -k : (r * 31 + k * 977) % 1000;
    for (int k = 0; k < 272; k++) u[k] = 0x5a5a5a5a, f[k] = -1234;
    image_words(u, base, o, n);
    image_words(f, fbase, o, n);
    for (int k = 0; k < n; k++) bad += u[k] != base[o[k]] || f[k] != fbase[o[k]];
    for (int k = n; k < 272; k++) bad += u[k] != 0x5a5a5a5a || f[k] != -1234;
  }
  volatile double zero = 0;
  const double v[] = {-__builtin_inf(), -1.5, 0, 2, 255, __builtin_inf(), zero / zero};
  for (int i = 0; i < 7; i++)
    for (int j = 0; j < 7; j++) {
      volatile float a = (float)v[i], b = (float)v[j];
      volatile double c = v[i], d = v[j];
      bad += !same(image_min_float(a, b), a != a ? b : b != b ? a : a < b ? a : b);
      bad += !same(image_max_float(a, b), a != a ? b : b != b ? a : a > b ? a : b);
      bad += !same(image_min_double(c, d), c != c ? d : d != d ? c : c < d ? c : d);
      bad += !same(image_max_double(c, d), c != c ? d : d != d ? c : c > d ? c : d);
    }
  printf("%s\n", bad ? "wrong" : "ok");
  return bad != 0;
}
