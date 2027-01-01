// cub::DeviceScan::ExclusiveScan with the program's own operator, through the host shim's kernels
// (lib/cuda/host/cub/device/device_scan_op.cuh, which the unit does not include: <cub/cub.cuh> is enough). The operator
// composes affine maps x -> a x + b (mod 2^32), which is associative and does not commute, so a scan that reorders or
// regroups wrongly shows. Sizes around the chunk (256) and the level (65536) boundaries, and one in place.
#include <cstdint>
#include <cstdio>
#include <vector>

#include <cub/cub.cuh>
#include <cuda_runtime.h>

struct Compose {   // f then g
  __host__ __device__ uint64_t operator()(const uint64_t &f, const uint64_t &g) const {
    const uint32_t fa = (uint32_t)(f >> 32), fb = (uint32_t)f, ga = (uint32_t)(g >> 32), gb = (uint32_t)g;
#ifdef MUTANT
    return (uint64_t)(fa * ga) << 32 | (uint32_t)(fa * gb + fb);   // g then f
#else
    return (uint64_t)(ga * fa) << 32 | (uint32_t)(ga * fb + gb);
#endif
  }
};
struct HostCompose {
  uint64_t operator()(uint64_t f, uint64_t g) const {
    const uint32_t fa = (uint32_t)(f >> 32), fb = (uint32_t)f, ga = (uint32_t)(g >> 32), gb = (uint32_t)g;
    return (uint64_t)(ga * fa) << 32 | (uint32_t)(ga * fb + gb);
  }
};

int main() {
  const uint64_t identity = 1ull << 32;
  const int sizes[] = {1, 2, 255, 256, 257, 4099, 65536, 65537, 200003};
  int bad = 0;
  cudaError_t err = cudaSuccess;
  for (int n : sizes) {
    std::vector<uint64_t> h(n), want(n), got(n);
    uint32_t seed = 12345u + (uint32_t)n;
    for (int i = 0; i < n; i++) {
      seed = seed * 1664525u + 1013904223u;
      const uint32_t a = seed | 1u;
      seed = seed * 1664525u + 1013904223u;
      h[i] = (uint64_t)a << 32 | seed;
    }
    uint64_t acc = identity;
    for (int i = 0; i < n; i++) { want[i] = acc; acc = HostCompose()(acc, h[i]); }
    uint64_t *din, *dout;
    cudaMalloc(&din, n * sizeof(uint64_t));
    cudaMalloc(&dout, n * sizeof(uint64_t));
    cudaMemcpy(din, h.data(), n * sizeof(uint64_t), cudaMemcpyHostToDevice);
    size_t bytes = 0;
    void *tmp = nullptr;
    cudaError_t e = cub::DeviceScan::ExclusiveScan(nullptr, bytes, din, dout, Compose(), identity, (uint32_t)n);
    if (e == cudaSuccess) e = cudaMalloc(&tmp, bytes);
    if (e == cudaSuccess) e = cub::DeviceScan::ExclusiveScan(tmp, bytes, din, dout, Compose(), identity, (uint32_t)n);
    if (e == cudaSuccess) e = cudaMemcpy(got.data(), dout, n * sizeof(uint64_t), cudaMemcpyDeviceToHost);
    int diff = 0;
    for (int i = 0; i < n; i++) diff += got[i] != want[i];
    // in place
    if (e == cudaSuccess) e = cub::DeviceScan::ExclusiveScan(tmp, bytes, din, din, Compose(), identity, (uint32_t)n);
    if (e == cudaSuccess) e = cudaMemcpy(got.data(), din, n * sizeof(uint64_t), cudaMemcpyDeviceToHost);
    for (int i = 0; i < n; i++) diff += got[i] != want[i];
    if (e != cudaSuccess) err = e;
    bad += diff != 0;
    cudaFree(din); cudaFree(dout); cudaFree(tmp);
  }
  printf("cub scan op: %s, %d of %d sizes mismatch\n", cudaGetErrorString(err), bad, (int)(sizeof sizes / sizeof sizes[0]));
  return bad != 0;
}
