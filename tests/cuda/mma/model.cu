// The model of the tensor cores (lib/cuda/nfcxx_tensor_core.h) against the GPU's own mma, bit by bit, on random inputs of several kinds.
#include <cuda_runtime.h>
#include <cstdio>
#include <cstdlib>
#include <vector>
#include "nfcxx_tensor_core.h"
using namespace nfcxx_tc;

// one m16n8 product per warp: A[16][k] and B[k][8] packed along k, `per` values a word
template <int kind> __global__ void run(const unsigned *A, const unsigned *B, const float *C, float *D) {
  const int l = threadIdx.x & 31, g = l >> 2, t = l & 3, w = (blockIdx.x * blockDim.x + threadIdx.x) >> 5;
  A += w * 128; B += w * 64; C += w * 128; D += w * 128;    // A: 16 rows of 8 words; B: 8 columns of 8 words
  const unsigned a0 = A[g * 8 + t], a1 = A[(g + 8) * 8 + t], a2 = A[g * 8 + 4 + t], a3 = A[(g + 8) * 8 + 4 + t];
  const unsigned b0 = B[g * 8 + t], b1 = B[g * 8 + 4 + t];
  float d0 = C[g * 8 + 2 * t], d1 = C[g * 8 + 2 * t + 1], d2 = C[(g + 8) * 8 + 2 * t], d3 = C[(g + 8) * 8 + 2 * t + 1];
#ifdef __CUDA_ARCH__
#define MMA(form) asm("mma.sync.aligned." form " {%0, %1, %2, %3}, {%4, %5, %6, %7}, {%8, %9}, {%0, %1, %2, %3};" \
      : "+f"(d0), "+f"(d1), "+f"(d2), "+f"(d3) : "r"(a0), "r"(a1), "r"(a2), "r"(a3), "r"(b0), "r"(b1))
  if constexpr (kind == 0) MMA("m16n8k16.row.col.f32.f16.f16.f32");
  if constexpr (kind == 1) MMA("m16n8k16.row.col.f32.bf16.bf16.f32");
  if constexpr (kind == 2) MMA("m16n8k8.row.col.f32.tf32.tf32.f32");
  if constexpr (kind == 3) MMA("m16n8k32.row.col.f32.e5m2.e5m2.f32");
  if constexpr (kind == 4) MMA("m16n8k32.row.col.f32.e4m3.e4m3.f32");
#endif
  D[g * 8 + 2 * t] = d0; D[g * 8 + 2 * t + 1] = d1; D[(g + 8) * 8 + 2 * t] = d2; D[(g + 8) * 8 + 2 * t + 1] = d3;
}

static unsigned long long state = 88172645463325252ull;
static unsigned rnd() { state ^= state << 13; state ^= state >> 7; state ^= state << 17; return (unsigned)(state >> 16); }
// kinds of input: 0 any bits, 1 exponents within 4 of the middle, 2 within 14, 3 the smallest exponents, 4 as 2 with many zeros, 5 the largest, 6 nearly all zeros of both signs
static unsigned value(Format f, int how) {
  const unsigned top = (1u << f.exp) - 1, man = rnd() & ((1u << f.man) - 1), sign = rnd() & 1, mid = top / 2;
  unsigned e = rnd() & top;
  if (how == 1) e = mid - 2 + rnd() % 5;
  if (how == 2 || how == 4 || how == 6) e = mid - (mid < 7 ? mid : 7) + rnd() % 15;
  if (how == 3) e = f.exp == 8 ? mid - 78 + rnd() % 12 : rnd() % 3;      // (bf16, tf32: products near and below 2^-133)
  if (how == 5) e = f.exp == 8 ? mid + 58 + rnd() % 7 : top - 1 - rnd() % 3;
  if (how && f.ieee && e >= top) e = top - 1;
  if ((how == 4 && rnd() % 4) || (how == 6 && rnd() % 32)) return sign << (f.exp + f.man);
  return sign << (f.exp + f.man) | e << f.man | man;
}
static float addend(Format f, int how) {
  const unsigned r = rnd() % 4, sign = rnd() << 31, man = rnd() & 0x7fffff;
  if (r == 0 || (how == 6 && r < 3)) return from_bits(sign & 0x80000000u);
  int e = 127 - 12 + (int)(rnd() % 24);
  if (how == 0) e = (int)(rnd() & 255);
  if (how == 3) e = f.exp == 8 ? (int)(rnd() % 3) : 127 - 50 + (int)(rnd() % 40);
  if (how == 5) e = f.exp == 8 ? 254 - (int)(rnd() % 4) : 127 + 2 * ((1 << (f.exp - 1)) - 1) - (int)(rnd() % 20);
  return from_bits(sign | (unsigned)e << 23 | man);
}

template <int kind> static int check(const char *name, Format f, int terms, int per, Core core, int warps) {
  int bad = 0;
  const int bits = 32 / per;
  for (int how = 0; how < 7; how++) {
    std::vector<unsigned> A(warps * 128), B(warps * 64);
    std::vector<float> C(warps * 128), D(warps * 128);
    auto fill = [&](std::vector<unsigned> &v) {
      for (auto &x : v) { x = 0; for (int i = 0; i < per; i++) { unsigned q = value(f, how); x |= (kind == 2 ? q << 13 : q) << (per == 1 ? 0 : i * bits); } }
    };
    fill(A); fill(B);
    for (auto &x : C) x = addend(f, how);
    unsigned *a, *b; float *c, *d;
    cudaMalloc(&a, A.size() * 4); cudaMalloc(&b, B.size() * 4); cudaMalloc(&c, C.size() * 4); cudaMalloc(&d, D.size() * 4);
    cudaMemcpy(a, A.data(), A.size() * 4, cudaMemcpyHostToDevice); cudaMemcpy(b, B.data(), B.size() * 4, cudaMemcpyHostToDevice);
    cudaMemcpy(c, C.data(), C.size() * 4, cudaMemcpyHostToDevice);
    run<kind><<<warps / 8, 256>>>(a, b, c, d);
    cudaMemcpy(D.data(), d, D.size() * 4, cudaMemcpyDeviceToHost);
    if (cudaError_t e = cudaGetLastError()) { printf("%s: %s\n", name, cudaGetErrorString(e)); return 1; }
    cudaFree(a); cudaFree(b); cudaFree(c); cudaFree(d);
    long wrong = 0, naive = 0, special = 0;
    for (int w = 0; w < warps; w++)
      for (int i = 0; i < 128; i++) {
        unsigned x[32], y[32];
        for (int k = 0; k < terms; k++) {
          const unsigned p = A[w * 128 + i / 8 * 8 + k / per], q = B[w * 64 + i % 8 * 8 + k / per];
          const unsigned m = per == 1 ? ~0u : (1u << bits) - 1, s = per == 1 ? 0 : k % per * bits;
          x[k] = p >> s & m; y[k] = q >> s & m;
          if (kind == 2) x[k] >>= 13, y[k] >>= 13;
        }
        const float got = D[w * 128 + i], c0 = C[w * 128 + i], want = dot(x, y, terms, c0, f, core);
        special += got != got || got - got != 0;
        double r = c0;
        for (int k = 0; k < terms; k++) {
          const Num p = decode(x[k], f), q = decode(y[k], f);
          r += (p.sign ^ q.sign ? -1.0 : 1.0) * __builtin_ldexp((double)p.m * q.m, p.e + q.e - 2 * f.man);
        }
        naive += to_bits((float)r) != to_bits(got);
        if (to_bits(got) != to_bits(want) && wrong++ < 2) {
          printf("  %s kind %d: got %08x want %08x c %08x;", name, how, to_bits(got), to_bits(want), to_bits(c0));
          for (int k = 0; k < terms; k++) printf(" %x*%x", x[k], y[k]);
          printf("\n");
        }
      }
    printf("%-5s kind %d: %ld of %d wrong; inf or NaN %ld; the rounded exact sum differs from the GPU in %ld\n", name, how, wrong, warps * 128, special, naive);
    bad += wrong != 0;
  }
  return bad;
}

int main(int argc, char **argv) {
  const int warps = argc > 1 ? atoi(argv[1]) / 8 * 8 : 8192;
  int bad = check<0>("f16", kF16, 16, 2, kBlackwell, warps);
  bad += check<1>("bf16", kBF16, 16, 2, kBlackwell, warps);
  bad += check<2>("tf32", kTF32, 8, 1, kBlackwell, warps);
  bad += check<3>("e5m2", kE5M2, 32, 4, kBlackwell, warps);
  bad += check<4>("e4m3", kE4M3, 32, 4, kBlackwell, warps);
  printf("%d kinds of input with a difference\n", bad);
  return bad != 0;
}
