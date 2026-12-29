#include <cstdio>
int main() { volatile double d = 3; volatile float f = 2; double x = 1.0 / d; d = x; f = f / 3; volatile long double q = 2; q = q * 3; printf("%g %g %g %d\n", x, (double)d, (double)f, (int)q); }
