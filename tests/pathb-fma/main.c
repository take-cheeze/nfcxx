#include <math.h>
extern double dot(double, double, double);
extern float dotf(float, float, float);
extern double acc(double, double, double, int);
int main(void) {
  if (dot(1.1, 2.2, 3.3) != fma(1.1, 2.2, 3.3)) return 1;
  if (dotf(1.1f, 2.2f, 3.3f) != fmaf(1.1f, 2.2f, 3.3f)) return 2;
  double a = 1.1, b = 2.2, c = 3.3, s = c;
  for (int i = 0; i < 3; i++) s = (a * b + a * c) + (b * c + s * a);
  if (acc(a, b, c, 3) != s) return 3;
  return 0;
}
