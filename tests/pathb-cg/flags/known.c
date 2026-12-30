#include <stdio.h>
int known(long, long, long *), passed(long, long, long *, int), cleared(long, long, long *), again(long, long *, int);
int changed(long, long, long *), used(long, long, long *, int), loop(long, long, long *);
int main(void) {
  int bad = 0;
  static const long v[] = {-3, 0, 3, 4, 5, 6, 7, 9};
  for (int i = 0; i < 8; i++)
    for (int j = 0; j < 8; j++) {
      long a = v[i], b = v[j], p = 99, lt = a < b;
      if (known(a, b, &p) != (lt ? 1 : 2) || p != (lt ? 20 : 0)) bad = 1, printf("FAIL known\n");
      for (int o = 0; o < 2; o++) {
        int f = o ? lt : a != 7;
        p = 99;
        if (passed(a, b, &p, o) != (f ? 1 : 2) || p != (o ? (lt ? 20 : 0) : 99)) bad = 1, printf("FAIL passed\n");
        p = 99;
        if (used(a, b, &p, o) != (f ? 11 : 20) || p != (o ? (lt ? 20 : 0) : 99)) bad = 1, printf("FAIL used\n");
        p = 99;
        if (again(a, &p, o) != (a < 5 ? 1 : 2) || p != (o ? 1 : 2)) bad = 1, printf("FAIL again\n");
      }
      p = 99;
      if (cleared(a, b, &p) != (a && b ? 1 : 2) || p != (a && b ? b : 99)) bad = 1, printf("FAIL cleared\n");
      p = 99;
      if (changed(a, b, &p) != (lt ? 1 : a != 3 ? 1 : 2) || p != (lt ? 20 : 99)) bad = 1, printf("FAIL changed\n");
      p = 99;
      { long n = a < 5 ? (b > 1 ? b - 1 : 0) : 0; if (loop(a, b, &p) != n) bad = 1, printf("FAIL loop %ld %ld %d\n", a, b, loop(a, b, &p)); }
    }
  if (!bad) printf("ok values\n");
  return bad;
}
