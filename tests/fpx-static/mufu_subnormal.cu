// What MUFU.RCP and MUFU.RSQ return for subnormal and tiny inputs on this GPU: the paper's
// model (eqs. 15-19) has inf only for +-0, and Section VII names "a very small finite MUFU
// operand producing infinity" as the gap behind its one missed exception (histo).
#include <cmath>
#include <cstdio>
#include <cstring>

__global__ void k(const float *x, float *rcp_ftz, float *rsq_ftz, float *rcp, float *rsq, int n) {
  int i = threadIdx.x;
  if (i >= n) return;
  float a = x[i], r;
  asm("rcp.approx.ftz.f32 %0, %1;" : "=f"(r) : "f"(a)); rcp_ftz[i] = r;
  asm("rsqrt.approx.ftz.f32 %0, %1;" : "=f"(r) : "f"(a)); rsq_ftz[i] = r;
  asm("rcp.approx.f32 %0, %1;" : "=f"(r) : "f"(a)); rcp[i] = r;
  asm("rsqrt.approx.f32 %0, %1;" : "=f"(r) : "f"(a)); rsq[i] = r;
}

static float bits(unsigned u) { float f; memcpy(&f, &u, 4); return f; }

int main() {
  const float in[] = {0.0f, -0.0f, bits(1), bits(0x007fffff), 1.17549435e-38f /* FLT_MIN */,
                      2.9387359e-39f /* 2^-128, subnormal */, 1e-30f, -bits(1)};
  const int n = sizeof in / sizeof in[0];
  float *d[5], h[4][8];
  for (auto &p : d) cudaMalloc(&p, sizeof in);
  cudaMemcpy(d[0], in, sizeof in, cudaMemcpyHostToDevice);
  k<<<1, 32>>>(d[0], d[1], d[2], d[3], d[4], n);
  for (int j = 0; j < 4; j++) cudaMemcpy(h[j], d[j + 1], sizeof in, cudaMemcpyDeviceToHost);
  if (cudaDeviceSynchronize() != cudaSuccess) { puts("CUDA error"); return 2; }
  printf("%-14s %-12s %-12s %-12s %-12s\n", "x", "rcp.ftz", "rsqrt.ftz", "rcp", "rsqrt");
  for (int i = 0; i < n; i++)
    printf("%-14g %-12g %-12g %-12g %-12g\n", in[i], h[0][i], h[1][i], h[2][i], h[3][i]);
  // Model gap: a nonzero finite input whose MUFU result is infinite.
  int gap = 0;
  for (int i = 2; i < n; i++)
    for (int j = 0; j < 4; j++) gap += std::isinf(h[j][i]);
  printf("nonzero finite inputs giving inf: %d\n", gap);
  return 0;
}
