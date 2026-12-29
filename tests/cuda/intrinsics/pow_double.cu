// double pow in device code. Powers of ten, which a compiler on the GPU scales its floating-point literals with: exact
// where the result is a double (up to 10^22), and within one unit in the last place of the host's elsewhere (the host's
// pow is not correctly rounded either). Fractional exponents and the special cases follow the host too.
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cuda_runtime.h>

__global__ void k(const double *x, const double *y, double *out, int n) {
  const int i = blockIdx.x * blockDim.x + threadIdx.x;
#ifdef MUTANT
  if (i < n) out[i] = pow(x[i], y[i]) * (1.0 + 1e-15);
#else
  if (i < n) out[i] = pow(x[i], y[i]);
#endif
}

static long long ulps(double a, double b) {
  long long p, q;
  memcpy(&p, &a, 8);
  memcpy(&q, &b, 8);
  return p > q ? p - q : q - p;
}

int main() {
  const int tens = 651, mixed = 4000;
  static const double special[][2] = {{0, 0}, {0, -1}, {-0.0, -3}, {-2, 3}, {-2, 0.5}, {INFINITY, -1}, {2, INFINITY},
                                      {0.5, INFINITY}, {2, 1024}, {2, -1074}, {2, -1080}, {-1, INFINITY}, {NAN, 0},
                                      {1, NAN}, {4, 0.5}, {1.5, 4097}, {-INFINITY, 3}, {-INFINITY, -2}, {0.0, 2.5}};
  const int specials = (int)(sizeof special / sizeof special[0]), n = tens + mixed + specials;
  static double x[tens + mixed + 32], y[tens + mixed + 32], got[tens + mixed + 32];
  for (int i = 0; i < tens; i++) { x[i] = 10.0; y[i] = i - 340; }
  unsigned seed = 99;
  for (int i = tens; i < tens + mixed; i++) {
    seed = seed * 1664525u + 1013904223u;
    x[i] = ldexp(1.0 + (seed >> 8) / 16777216.0, (int)(seed % 41) - 20);
    seed = seed * 1664525u + 1013904223u;
    y[i] = i % 3 == 0 ? (double)((int)(seed % 600) - 300) : ((seed >> 8) / 16777216.0 - 0.5) * 60.0;
  }
  for (int i = 0; i < specials; i++) { x[tens + mixed + i] = special[i][0]; y[tens + mixed + i] = special[i][1]; }
  double *dx, *dy, *dout;
  cudaMalloc(&dx, n * 8); cudaMalloc(&dy, n * 8); cudaMalloc(&dout, n * 8);
  cudaMemcpy(dx, x, n * 8, cudaMemcpyHostToDevice);
  cudaMemcpy(dy, y, n * 8, cudaMemcpyHostToDevice);
  k<<<(n + 255) / 256, 256>>>(dx, dy, dout, n);
  const cudaError_t e = cudaDeviceSynchronize();
  cudaMemcpy(got, dout, n * 8, cudaMemcpyDeviceToHost);
  int wrong = 0;
  for (int i = 0; i < n; i++) {
    const double want = pow(x[i], y[i]);
    const bool exact = i < tens && y[i] >= 0 && y[i] <= 22;
    const bool same = (got[i] != got[i] && want != want) || (exact ? got[i] == want : ulps(got[i], want) <= 1);
    if (!same && wrong++ < 5) printf("  pow(%a, %a) = %a, want %a\n", x[i], y[i], got[i], want);
  }
  printf("pow double: %s, %d mismatches\n", cudaGetErrorString(e), wrong);
  return wrong != 0;
}
