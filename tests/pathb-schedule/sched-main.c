#include <stdio.h>
#include <stdint.h>
extern int64_t f(int64_t, int64_t, int64_t *);
int main(void) {
  int64_t a[3] = {5, 7, -3};
  int checks[][3] = {{10, 3, 0}, {-7, 2, 1}, {13, 4, 2}, {0, 5, 0}, {100, 7, 1}};
  for (int i = 0; i < 5; i++) {
    int64_t n = checks[i][0], d = checks[i][1], v = a[checks[i][2]];
    int64_t want = (n * n) / d + 2 * v;
    int64_t got = f(n, d, &a[checks[i][2]]);
    if (got != want) { printf("FAIL n=%lld d=%lld v=%lld got=%lld want=%lld\n", (long long)n, (long long)d, (long long)v, (long long)got, (long long)want); return 1; }
  }
  puts("ok"); return 0;
}
