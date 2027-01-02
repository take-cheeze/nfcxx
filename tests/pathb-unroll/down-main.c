extern long sumdown(long x, int n, int end);
extern long sumdown2(long x, int n);
extern long sumdown3(long x, int n, int end);
extern long sumdown4(long x, int n, int end);
#include <stdio.h>
static long ref(long x, int n, int end, int step) { long s = 0; for (int i = n; i > end; i -= step) s += x + (long)i * i; return s; }
int main(void) {
  int bad = 0;
  for (int n = -3; n <= 40; n++) {
    if (sumdown(0, n, 0) != ref(0, n, 0, 1)) { printf("sumdown(%d) got %ld want %ld\n", n, sumdown(0, n, 0), ref(0, n, 0, 1)); bad = 1; }
    if (sumdown2(0, n) != ref(0, n, 0, 3)) { printf("sumdown2(%d) got %ld want %ld\n", n, sumdown2(0, n), ref(0, n, 0, 3)); bad = 1; }
    for (int e = -2; e <= 6; e++) {
      if (sumdown4(1, n, e) != ref(1, n, e, 4)) { printf("sumdown4(%d,%d) got %ld want %ld\n", n, e, sumdown4(1, n, e), ref(1, n, e, 4)); bad = 1; }
    }
    if (n >= 0)
      for (int e = 0; e <= 6; e++) {
        if (((n - e) & 1) != 0) continue;   // stepping by 2 never lands on an odd end
        if (sumdown3(1, n, e) != ref(1, n, e, 2)) { printf("sumdown3(%d,%d) got %ld want %ld\n", n, e, sumdown3(1, n, e), ref(1, n, e, 2)); bad = 1; }
      }
  }
  if (!bad) printf("down ok\n");
  return bad;
}
