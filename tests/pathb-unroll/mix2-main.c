extern long sumcopy(long x, long n);
extern long sumdownmix(long x, long n);
#include <stdio.h>
static long ref(long x, long n, int down) { long s = 0; if (!down) { for (long i = 0; i < n; i++) s += x + i * i; } else { for (long i = n; i > 0; i -= 2) s += x + i * i; } return s; }
int main(void) {
  int bad = 0;
  for (long n = -3; n <= 40; n++) {
    if (sumcopy(7, n) != ref(7, n, 0)) { printf("sumcopy(%ld) got %ld want %ld\n", n, sumcopy(7, n), ref(7, n, 0)); bad = 1; }
    if (((n - 0) & 1) == 0 && sumdownmix(7, n) != ref(7, n, 1)) { printf("sumdownmix(%ld) got %ld want %ld\n", n, sumdownmix(7, n), ref(7, n, 1)); bad = 1; }
  }
  if (!bad) printf("mix2 ok\n");
  return bad;
}
