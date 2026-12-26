/* GNU C: declarations of parameters before the parameters, more than one __extension__, and an integer that has a pointer added. */
#include <stdio.h>
__extension__ __extension__ int zz = 3;
int f(int n; int a[n], int n) { int s = 0; for (int i = 0; i < n; i++) s += a[i]; return s; }
int g(int c; int *b; int a; int a, int *b, int c) { return a * 100 + *b * 10 + c; }
int h(int n; int (*p)(int x, int y), int n) { return p(n, 2); }
int sub(int x, int y) { return x - y; }
int main(void) {
  int v[3] = {1, 2, 3}, i = 3;
  char *p = (char *)0x1000;
  int *q = (int *)0x1000;
  short s = 1;
  long l = 5;
  char c = -1;
  __extension__ __extension__ __extension__ int k = __extension__ __extension__ 4;
  i += p;
  printf("%x\n", i);
  i = 3;
  i += q;
  s += q;
  l += p;
  c += q;
  printf("%x %x %lx %d\n", i, s, l, c);
  i = 1;
#pragma omp atomic
  i += q;
  printf("%x\n", i);
  printf("%d %d %d %d %d\n", f(v, 3), g(1, &v[1], 3), zz, k, h(sub, 9));
  return 0;
}
