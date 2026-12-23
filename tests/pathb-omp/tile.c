#include <stdio.h>
#include <omp.h>
int main(void) {
  int i, j, k = 100, a[10][7], n = 0, o[70], c = 0, last = -1, b[40]; char *q, buf[41] = "";
#pragma omp tile sizes(4, 3)
  for (i = 0; i < 10; i++) for (j = 0; j < 7; j++) { if (j == 5) continue; o[n++] = i * 10 + j; }
  for (i = 0; i < n; i++) printf("%d ", o[i]); printf("\n");
#pragma omp parallel for reduction(+ : c)
#pragma omp tile sizes(4, 3)
  for (i = 9; i >= 0; i--) for (j = 1; j < 14; j += 2) { a[i][j / 2] = i * j; c++; }
  for (i = 0, k = 0; i < 10; i++) for (j = 0; j < 7; j++) k += a[i][j]; printf("%d %d\n", k, c);
  c = 0;
#pragma omp parallel num_threads(3)
#pragma omp for collapse(2) schedule(dynamic) reduction(+ : c)
#pragma omp tile sizes(c + 2, 5)
  for (int x = 0; x < 9; x++) for (int y = 0; y <= x % 1 + 11; y++) c += x * y;
  printf("%d\n", c);
#pragma omp parallel for schedule(static, 1) num_threads(2) lastprivate(last)
#pragma omp unroll partial(4)
  for (i = 0; i < 38; i++) { b[i] = omp_get_thread_num(); last = i; }
  for (i = 0; i < 38; i++) printf("%d", b[i]); printf(" %d\n", last);
#pragma omp unroll full
  for (i = 0; i < 4; i++) printf("%d", i);
#pragma omp unroll partial
  for (i = 0; i < 4; i++) printf("%d", i);
#pragma omp simd
#pragma omp unroll partial(2)
  for (i = 0; i < 4; i++) b[i] = i;
  for (i = 0; i < 4; i++) printf("%d", b[i]); printf("\n");
  k = 5; q = buf;
#pragma omp parallel for linear(k : 3) linear(q) schedule(dynamic, 3)
  for (i = 0; i < 40; i++) { b[i] = k; *q++ = (char)('a' + i % 26); k += 3; }
  printf("%d %d %d %d %s\n", b[0], b[39], k, (int)(q - buf), buf);
#pragma omp tile sizes(0)
  for (i = 0; i < 3; i++) printf("%d", i);
#pragma omp tile sizes(5)
  for (i = 3; i < 3; i++) printf("no");
  printf("\n");
  return 0;
}
