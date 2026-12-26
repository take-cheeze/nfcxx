#include "classes.h"
#define DEF(T) T id_##T(int a, T t, long b, double c, int *ok) { *ok = a == 1 && b == 2 && c == 3; return t; } \
  T va_##T(int n, ...) { va_list l; va_start(l, n); T t = va_arg(l, T); if (va_arg(l, int) != 7 || va_arg(l, double) != 8) __builtin_trap(); va_end(l); return t; }
ALL(DEF)
M va_M(int n, ...) { va_list l; va_start(l, n); int k = va_arg(l, int); M m = va_arg(l, M); if (k != 5) __builtin_trap(); va_end(l); return m; }
int vs(int n, ...) { va_list l; va_start(l, n); int s = 0; for (int i = 0; i < n; i++) { int k = va_arg(l, int); B b = va_arg(l, B); s = s * 3 + k + (int)b.x + (int)b.y * 2 + (int)b.z * 5; } va_end(l); return s; }
