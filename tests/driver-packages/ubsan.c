#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
static int a[4];
int f(int k, int x) {
  switch (k) {
  case 0: return x + INT_MAX;
  case 1: return 5 / x;
  case 2: return 1 << (x + 40);
  case 3: return a[x + 3];
  case 4: return *(int *)(long long)(x - 1);
  case 5: __builtin_unreachable();
  case 6: return (int)(x * 1e30);
  case 7: return (x - 1 + INT_MIN) / -x;
  }
  return 0;
}
int main(int c, char **v) { printf("%d\n", f(atoi(v[1]), atoi(v[2]))); return 0; }
