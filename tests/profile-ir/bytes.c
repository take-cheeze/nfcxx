/* Kernels whose memory traffic is known by hand, one per line (tests/profile-ir/bytes.py): inlined copies keep their line. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define N 10000
#define M 100

double sum(const double *a, long n) { double s = 0; for (long i = 0; i < n; i++) s += a[i]; return s; }
void saxpy(float *y, const float *x, float k, long n) { for (long i = 0; i < n; i++) y[i] += k * x[i]; }
void matmul(double *c, const double *a, const double *b, long n) {
  for (long i = 0; i < n; i++) for (long j = 0; j < n; j++) {
    double s = 0;
    for (long k = 0; k < n; k++) s += a[i * n + k] * b[k * n + j];
    c[i * n + j] = s;
  }
}
void bytes_set(unsigned char *p, long n) { for (long i = 0; i < n; i++) p[i] = 1; }
void bulk_copy(char *d, const char *s, size_t n) { memcpy(d, s, n); }
void bulk_move(char *d, const char *s, size_t n) { memmove(d, s, n); }
void bulk_set(char *d, size_t n) { memset(d, 0, n); }

int main(void) {
  double *a = calloc(N, sizeof *a), *b = calloc(N, sizeof *b), *c = calloc(N, sizeof *c);
  float *x = calloc(N, sizeof *x), *y = calloc(N, sizeof *y);
  volatile long n = N, m = M;
  double s = sum(a, n);
  saxpy(y, x, 2, n);
  matmul(c, a, b, m);
  bytes_set((unsigned char *)b, n);
  bulk_copy((char *)c, (char *)a, n * sizeof *a);
  bulk_move((char *)c, (char *)a, n);
  bulk_set((char *)c, n * 3);
  printf("%g %g\n", s, c[0]);
  return 0;
}
