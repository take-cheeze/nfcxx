/* Kernels of known growth, one loop to a line, for tools/prof/complexity.c (tests/prof/complexity.sh): scaling N */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned seed = 1;
static int rnd(void) { seed = seed * 1103515245u + 12345u; return (int)(seed >> 8); }

int main(int argc, char **argv) {
  long n = argc > 1 ? atol(argv[1]) : 1000;
  int *a = malloc((size_t)n * sizeof *a), *b = malloc((size_t)n * sizeof *b), *t = malloc((size_t)n * sizeof *t);
  long s = 0;
  for (long i = 0; i < n; i++) a[i] = b[i] = rnd();
  for (long i = 0; i < n; i++) s += a[i];                                                           /* SUM */
  for (long i = 0; i < n; i++) { memmove(t + 1, t, (size_t)i * sizeof *t); t[0] = a[i]; }           /* MEMMOVE */
  for (long i = 1; i < n; i++) { int v = b[i]; long j = i; while (j > 0 && b[j - 1] > v) { b[j] = b[j - 1]; j--; } b[j] = v; } /* INSERTION */
  for (long w = 1; w < n; w *= 2) {
    for (long l = 0; l < n; l += 2 * w) {
      long m = l + w < n ? l + w : n, r = l + 2 * w < n ? l + 2 * w : n, i = l, j = m, o = l;
      while (i < m && j < r) t[o++] = a[j] < a[i] ? a[j++] : a[i++];                                /* MERGE */
      while (i < m) t[o++] = a[i++];
      while (j < r) t[o++] = a[j++];
    }
    int *x = a; a = t; t = x;
  }
  printf("%ld %d %d\n", s, a[0], b[0]);
  return 0;
}
