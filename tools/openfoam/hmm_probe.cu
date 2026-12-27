// Can a kernel reach memory the program did not allocate through CUDA (a host new[] array and a stack array)?
// OpenFOAM's offload passes exactly such pointers to its kernels. Needs Linux HMM or ATS. Exit 0: yes.
#include <cstdio>
#include <cuda_runtime.h>

__global__ void add(const double *x, double *y, int n) {
  int i = blockIdx.x * blockDim.x + threadIdx.x;
  if (i < n) y[i] = x[i] + 1.0;
}

static int run(const char *what, const double *x, double *y, int n) {
  add<<<(n + 255) / 256, 256>>>(x, y, n);
  cudaError_t e = cudaDeviceSynchronize();
  if (e != cudaSuccess) { printf("%s: %s\n", what, cudaGetErrorString(e)); return 1; }
  for (int i = 0; i < n; i++)
    if (y[i] != x[i] + 1.0) { printf("%s: wrong value at %d\n", what, i); return 1; }
  printf("%s: ok\n", what);
  return 0;
}

int main() {
  int pageable = 0, host_tables = 0;
  cudaDeviceGetAttribute(&pageable, cudaDevAttrPageableMemoryAccess, 0);
  cudaDeviceGetAttribute(&host_tables, cudaDevAttrPageableMemoryAccessUsesHostPageTables, 0);
  printf("pageableMemoryAccess=%d usesHostPageTables=%d\n", pageable, host_tables);
  if (!pageable) return 2;
  const int n = 100000, m = 1024;
  double *x = new double[n], *y = new double[n], sx[m], sy[m];
  for (int i = 0; i < n; i++) x[i] = i;
  for (int i = 0; i < m; i++) sx[i] = i;
  int bad = run("heap", x, y, n);
  bad |= run("stack", sx, sy, m);
  delete[] x;
  delete[] y;
  return bad;
}
