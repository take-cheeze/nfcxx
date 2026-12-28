// rint, floor, ceil and trunc as instructions (fpmath.cpp), in vector loops and alone, against the C library's; and the
// conversion to int32_t that the image filters' generator writes (host_image.rb: image_held_*), which a vector loop takes,
// also of what its range does not hold. A conversion without it still ends the program then: run "rounds trap X".
#include <fenv.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "take.h"

#define N 64
static const double in[] = {0.0, -0.0, 0.5, -0.5, 1.5, -1.5, 2.5, -2.5, 3.7, -3.7, 1e-300, -1e-300, 4503599627370495.5,
                            -4503599627370495.5, 9007199254740993.0, 1e300, -1e300, INFINITY, -INFINITY, NAN, 255.5, 2147483646.5,
                            2147483647.0, 2147483647.75, 2147483648.0, -2147483648.0, -2147483648.75, -2147483649.0, 3e9, -3e9};
#define ROUND(F, T) __attribute__((noinline)) void v_##F(T *restrict o, const T *restrict x) { for (int k = 0; k < N; k++) o[k] = __builtin_##F(x[k]); } \
  __attribute__((noinline)) T s_##F(T x) { return __builtin_##F(x); } T (*volatile l_##F)(T) = F;
ROUND(rint, double) ROUND(floor, double) ROUND(ceil, double) ROUND(trunc, double)
ROUND(rintf, float) ROUND(floorf, float) ROUND(ceilf, float) ROUND(truncf, float)
__attribute__((noinline)) void held(int32_t *restrict o, const double *restrict x) { for (int k = 0; k < N; k++) o[k] = (int32_t)image_held_double(x[k]); }
__attribute__((noinline)) void heldf(int32_t *restrict o, const float *restrict x) { for (int k = 0; k < N; k++) o[k] = (int32_t)image_held_float(x[k]); }
__attribute__((noinline)) void bare(int32_t *restrict o, const double *restrict x) { for (int k = 0; k < N; k++) o[k] = (int32_t)x[k]; }

static int bad;
#define CHECK(F, T) do { v_##F(o_##T, x_##T); for (int k = 0; k < N; k++) { const T w = l_##F(x_##T[k]), g = s_##F(x_##T[k]); \
  if (!same_##T(o_##T[k], w) || !same_##T(g, w)) bad++, printf("%s %a: %a %a, not %a\n", #F, (double)x_##T[k], (double)o_##T[k], (double)g, (double)w); } } while (0)
static int same_double(double a, double b) { return memcmp(&a, &b, sizeof a) == 0 || (a != a && b != b); }
static int same_float(float a, float b) { return memcmp(&a, &b, sizeof a) == 0 || (a != a && b != b); }

int main(int argc, char **argv) {
  static double x_double[N], o_double[N];
  static float x_float[N], o_float[N];
  static int32_t o[N];
  if (argc > 2) {
    for (int k = 0; k < N; k++) x_double[k] = k == 37 ? atof(argv[2]) : k;
    bare(o, x_double);
    return printf("%d\n", o[37]), 0;
  }
  for (int k = 0; k < N; k++) x_double[k] = in[k % (sizeof in / sizeof *in)], x_float[k] = (float)x_double[k];
  static const int modes[] = {FE_TONEAREST, FE_UPWARD, FE_DOWNWARD, FE_TOWARDZERO}; // rint's is the current one
  for (int m = 0; m < 4; m++) {
    fesetround(modes[m]);
    CHECK(rint, double); CHECK(floor, double); CHECK(ceil, double); CHECK(trunc, double);
    CHECK(rintf, float); CHECK(floorf, float); CHECK(ceilf, float); CHECK(truncf, float);
  }
  fesetround(FE_TONEAREST);
  held(o, x_double);
  for (int k = 0; k < N; k++) {
    const double x = x_double[k];
    const int32_t w = x != x || x <= -2147483648.0 ? INT32_MIN : x >= 2147483647.0 ? INT32_MAX : (int32_t)x;
    if (o[k] != w) bad++, printf("held %a: %d, not %d\n", x, o[k], w);
  }
  heldf(o, x_float);
  for (int k = 0; k < N; k++) {
    const float x = x_float[k];
    const int32_t w = x != x || x <= -2147483648.0f ? INT32_MIN : x >= 2147483648.0f ? 2147483520 : (int32_t)x;
    if (o[k] != w) bad++, printf("heldf %a: %d, not %d\n", (double)x, o[k], w);
  }
  if (!bad) puts("ok");
  return bad != 0;
}
