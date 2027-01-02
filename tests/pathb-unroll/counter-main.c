#include <stdio.h>
extern long sumsq(long, int);
int main(void) {
  for (int n = -3; n <= 17; n++) {
    long want = 0;
    for (int i = 0; i < n; i++) want += 7 + (long)i * i;
    long got = sumsq(7, n);
    if (got != want) { printf("n=%d got %ld want %ld\n", n, got, want); return 1; }
  }
  printf("all ok\n");
  return 0;
}
