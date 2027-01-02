#include <stdio.h>
extern long stride(long, int);
int main(void) {
  for (int n = -3; n <= 40; n++) {
    long want = 0;
    for (int i = 0; i < n; i += 3) want += 7 + (long)i * i;
    long got = stride(7, n);
    if (got != want) { printf("n=%d got %ld want %ld\n", n, got, want); return 1; }
  }
  printf("all ok\n");
  return 0;
}
