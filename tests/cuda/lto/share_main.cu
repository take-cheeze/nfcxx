// Device variables across files (-flto): share_lib.cu defines them, kernels and the host of both files use them.
#include <cuda_runtime.h>
#include <stdio.h>
#include "share.cuh"
static __device__ int local = 1;                   // share_lib.cu has its own
__global__ void main_kernel(int *out) {
  if (threadIdx.x != 0) return;
  add_total(weights[1]);
  shared_inline = shared_inline + 1;
  out[0] = total;
  out[1] = local;
  out[2] = both_sides(20);
}
void lib_run(int *d);
int lib_local_set(int v);
int main() {
  int *d = nullptr, h[3], bad = 0;
  auto check = [&](const char *what, int got, int want) { if (got != want) { printf("%s: got %d, want %d\n", what, got, want); bad++; } };
  check("malloc", cudaMalloc((void **)&d, sizeof h), cudaSuccess);
  auto fetch = [&] { check("sync", cudaDeviceSynchronize(), cudaSuccess); check("copy", cudaMemcpy(h, d, sizeof h, cudaMemcpyDeviceToHost), cudaSuccess); };
  main_kernel<<<1, 1>>>(d);
  fetch();
  check("total", h[0], 2);
  check("main's local", h[1], 1);
  check("both_sides on the device", h[2], 41);
  check("both_sides on the host", both_sides(3), 7);
  // the host of this file writes a variable of the other one, and the other file's kernel sees it
  int w[4] = {5, 6, 7, 8}, l = 50;
  check("weights", cudaMemcpyToSymbol(weights, w, sizeof w), cudaSuccess);
  check("local", cudaMemcpyToSymbol(local, &l, sizeof l), cudaSuccess);
  check("lib's local", lib_local_set(60), cudaSuccess);
  lib_run(d);
  fetch();
  check("total from both files", h[0], 2 + 7);
  check("lib's local value", h[1], 60);
  check("the inline variable", h[2], 1001);
  main_kernel<<<1, 1>>>(d);
  fetch();
  check("total again", h[0], 9 + 6);
  check("main's local value", h[1], 50);
  int t = 0;
  check("from total", cudaMemcpyFromSymbol(&t, total, sizeof t), cudaSuccess);
  check("total on the host", t, 15);
  puts(bad ? "share: FAILED" : "share: ok");
  return bad != 0;
}
