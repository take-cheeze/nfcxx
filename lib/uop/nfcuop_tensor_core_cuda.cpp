// The CUDA kernel of nfcxx::TensorCoreMatMul (nfcuop_tensor_core.hpp). A block of 4 warps computes 64 x 64 elements: it copies 8 KB of
// each operand at a time to shared memory in the product's format, B transposed, and each warp multiplies them for its 32 x 32
// elements, which stay in registers from one copy to the next. What a tile has outside the matrices is zeros.
#include "nfcuop_cuda_graph.hpp"
#include "nfcuop_tensor_core.hpp"

namespace nfcuop {

namespace {

const char* const kKernel = R"(
#include <cuda_fp16.h>
__device__ __forceinline__ unsigned tc_bits(float x) { return __float_as_uint(x); }
// Float32 to a format with its exponent, to nearest even; the bits stay where they are
template <int CUT> __device__ __forceinline__ unsigned tc_round(float x) {
  const unsigned u = tc_bits(x), m = u & 0x7fffffffu, half = 1u << (CUT - 1), rest = m & ((1u << CUT) - 1u);
  if (m > 0x7f800000u) return 0x7fc00000u;
  return (u & 0x80000000u) | ((m >> CUT) + (rest > half || (rest == half && (m >> CUT & 1u)))) << CUT;
}
__device__ __forceinline__ float tc_low(float x) {   // what tf32 leaves of x
  const float hi = __uint_as_float(tc_round<13>(x)), lo = x - hi;
  return lo - lo == 0.0f ? lo : 0.0f;
}
__device__ __forceinline__ void tc_put(unsigned short* p, float x) {
  *p = BF16 ? (unsigned short)(tc_round<16>(x) >> 16) : __half_as_ushort(__float2half_rn(x));
}
__device__ __forceinline__ void tc_put(unsigned* p, float x) { *p = tc_round<13>(x); }

__global__ void tc_matmul(const float* __restrict__ A, const float* __restrict__ B, float* __restrict__ C) {
  constexpr int T = 64, E = 16 / sizeof(WORD), KC = 8 * E;   // KC: the depth in shared memory; an instruction takes 2 E of it
  __shared__ __align__(16) WORD sa[T * KC];
  __shared__ __align__(16) WORD sb[T * KC];
  const int t = threadIdx.x, lane = t & 31, wm = (t >> 5 & 1) * 32, wn = (t >> 6) * 32;
  const int m0 = blockIdx.y * T, n0 = blockIdx.x * T;
  float c[2][4][4];
  #pragma unroll
  for (int i = 0; i < 32; i++) c[i >> 4][i >> 2 & 3][i & 3] = 0.0f;
  for (int pass = SPLIT ? 0 : 2; pass < 3; pass++) {
    for (int k0 = 0; k0 < K; k0 += KC) {
      __syncthreads();
      for (int j = t; j < T * KC; j += 128) {
        const int m = m0 + j / KC, k = k0 + j % KC;
        const float x = m < M && k < K ? A[(size_t)m * K + k] : 0.0f;
        tc_put(sa + j, SPLIT && pass == 0 ? tc_low(x) : x);
      }
      for (int j = t; j < T * KC; j += 128) {
        const int n = n0 + j % T, k = k0 + j / T;
        const float x = n < N && k < K ? B[(size_t)k * N + n] : 0.0f;
        tc_put(sb + j % T * KC + j / T, SPLIT && pass == 1 ? tc_low(x) : x);
      }
      __syncthreads();
      for (int kk = 0; kk < KC && k0 + kk < K; kk += 2 * E) {
        unsigned a[2][4], b[4][2];
        // each thread gives the address of 16 bytes of a row, and gets 4 bytes of 4 rows: of rows lane / 4 and 8 further, twice along k
        const int row = lane & 15, half = kk + (lane >> 4) * E;
        #pragma unroll
        for (int i = 0; i < 2; i++) {
          const WORD* p = sa + (wm + i * 16 + row) * KC + half;
#ifdef __CUDA_ARCH__
          asm volatile("ldmatrix.sync.aligned.m8n8.x4.b16 {%0, %1, %2, %3}, [%4];" : "=r"(a[i][0]), "=r"(a[i][1]), "=r"(a[i][2]), "=r"(a[i][3]) : "l"(p));
#endif
        }
        #pragma unroll
        for (int i = 0; i < 2; i++) {
          const WORD* p = sb + (wn + i * 16 + row) * KC + half;
#ifdef __CUDA_ARCH__
          asm volatile("ldmatrix.sync.aligned.m8n8.x4.b16 {%0, %1, %2, %3}, [%4];" : "=r"(b[2 * i][0]), "=r"(b[2 * i + 1][0]), "=r"(b[2 * i][1]), "=r"(b[2 * i + 1][1]) : "l"(p));
#endif
        }
        #pragma unroll
        for (int i = 0; i < 8; i++) {
          float* d = c[i >> 2][i & 3];
          const unsigned *x = a[i >> 2], *y = b[i & 3];
#ifdef __CUDA_ARCH__
          asm volatile("mma.sync.aligned." MMA " {%0, %1, %2, %3}, {%4, %5, %6, %7}, {%8, %9}, {%0, %1, %2, %3};"
                       : "+f"(d[0]), "+f"(d[1]), "+f"(d[2]), "+f"(d[3]) : "r"(x[0]), "r"(x[1]), "r"(x[2]), "r"(x[3]), "r"(y[0]), "r"(y[1]));
#endif
        }
      }
    }
  }
  #pragma unroll
  for (int i = 0; i < 32; i++) {
    const int m = m0 + wm + (i >> 4) * 16 + (i >> 1 & 1) * 8 + lane / 4, n = n0 + wn + (i >> 2 & 3) * 8 + lane % 4 * 2 + (i & 1);
    if (m < M && n < N) C[(size_t)m * N + n] = c[i >> 4][i >> 2 & 3][i & 3];
  }
}
static cudaError_t tc_launch(void* const* b, cudaStream_t s) {
  tc_matmul<<<dim3((N + 63) / 64, (M + 63) / 64), 128, 0, s>>>((const float*)b[0], (const float*)b[1], (float*)b[2]);
  return cudaGetLastError();
}
)";

}  // namespace

void register_tensor_core_cuda() {
  register_tensor_core();
  register_cuda_op("nfcxx", "TensorCoreMatMul", [](const CudaNode& n) {
    for (const std::vector<bool>& h : {n.half_in, n.half_out}) for (bool x : h) if (x) throw Error("TensorCoreMatMul: its buffers are Float32, not fp16");
    const Shape &a = n.graph.value(n.node.inputs[0]).shape, &b = n.graph.value(n.node.inputs[1]).shape;
    const std::string f = n.node.attr("format")->s;
    const bool tf32 = f == "tf32" || f == "tf32x2";
    const std::string t = tf32 ? "tf32" : f;
    if (CudaToolchain::from_env().vulkan) throw Error("TensorCoreMatMul: the Vulkan target has no tensor cores (NFCXX_CUDA_TARGET=vulkan)");
    CudaCustom c;
    c.source = "#define M " + std::to_string(a[0]) + "\n#define K " + std::to_string(a[1]) + "\n#define N " + std::to_string(b[1]) + "\n#define WORD " + (tf32 ? "unsigned" : "unsigned short") +
               "\n#define BF16 " + (f == "bf16" ? "1" : "0") + "\n#define SPLIT " + (f == "tf32x2" ? "1" : "0") + "\n#define MMA \"m16n8k" + (tf32 ? "8" : "16") + ".row.col.f32." + t + "." + t +
               ".f32\"\n" + kKernel;
    c.entry = "tc_launch";
    return c;
  });
}

}  // namespace nfcuop
