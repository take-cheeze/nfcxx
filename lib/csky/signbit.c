/* glibc's names for signbit, which the front end's <math.h> handling calls; newlib has only the macro */
int __signbit(double x) { return __builtin_signbit(x); }
int __signbitf(float x) { return __builtin_signbit(x); }
