#include "abi.h"
#include <stdarg.h>
ci f1(ci a, int b, cl c, double d, cuc e, cs f, cl g, ci h, cl i, cuc j) { return a + b * (ci)c - (ci)d + (ci)e * 3 + (ci)f + (ci)g * 5 + h * 7 + (ci)i * 11 + (ci)j * 13; }
cl f2(cl a, cc b) { return a * b; } cuc f3(cuc a) { return ~a; } cs f4(cs a, struct S s) { return a + (cs)s.a + (cs)s.b; }
struct S f5(struct S s, ci k) { s.a += k; s.b++; return s; } struct L f6(struct L l) { l.a = -l.a; l.k++; return l; } cc f7(cc a, cc b) { return a - b; }
ci fv(int n, ...) { va_list ap; ci r = 0; va_start(ap, n); while (n--) { r = r * 3 + va_arg(ap, ci); r += (ci)va_arg(ap, cl); r -= (ci)va_arg(ap, cuc); } va_end(ap); return r; }
