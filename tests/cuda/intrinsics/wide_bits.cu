// What gpucc (a compiler written in CUDA) needs of the device side: __clzll, __ffsll, the funnel shifts, ldexp,
// atomicSub, the 64-bit atomicCAS, clock64, ulonglong2, a `static __device__ __constant__ const` table, 8- and
// 16-bit constants, a static const
// aggregate whose zero fields include a bool, and a template kernel whose parameter list has a `=` in a comment.
// Prints "wide bits: no error, 0 mismatches".
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cuda_runtime.h>

static __device__ __constant__ const uint8_t TABLE[4] = {
    3, 5, 7, 11};

struct Value {
  unsigned kind;
  bool known;
  unsigned char pad[3];
};

__device__ Value pick(int i) {
  static const Value none = {0, false, {0, 0, 0}};
  static const Value some = {6, true, {0, 0, 0}};
  return i & 1 ? some : none;
}

// three bytes of padding after `c`, which the initializer does not name
struct Padded {
  unsigned kind;
  unsigned char c;
};

__device__ Padded padded(int i) {
  static const Padded a = {6, 1};
  static const Padded b = {9, 2};
  return i & 1 ? a : b;
}

static const int N = 64;
static constexpr uint16_t EMPTY16 = 0xFFFFu;
static constexpr int8_t MINUS8 = -8;
static const int COLS = 10;

template <int K>
__global__ void kern(const unsigned long long *in, long long *out, double *scaled, unsigned long long *slots, int *count,
                     int phase, // 0=first, 1=second
                     unsigned long long *ticks) {
  int i = threadIdx.x;
  unsigned long long v = in[i];
  unsigned lo = (unsigned)v, hi = (unsigned)(v >> 32);
  long long *o = out + i * COLS;
  o[0] = __clzll((long long)v);
  o[1] = __ffsll((long long)v);
  o[2] = __funnelshift_r(lo, hi, (unsigned)i);
  o[3] = __funnelshift_l(lo, hi, (unsigned)i);
  o[4] = TABLE[i & 3] + K + phase;
  Value x = pick(i);
  Padded p = padded(i);
  o[5] = x.kind + (x.known ? 1 : 0) + p.kind * 100 + p.c * 1000;
  ulonglong2 pair = make_ulonglong2(v, ~v);
  o[6] = (long long)(pair.x ^ pair.y);
  o[7] = (long long)atomicCAS(&slots[i], 0ULL, v);
  o[8] = atomicSub(count, 1) >= -N;
  // the address is taken, so the constants are loaded from their globals
  const uint16_t *e = &EMPTY16;
  const int8_t *m = &MINUS8;
  o[9] = (long long)e[phase - 1] * 100 + m[phase - 1];
  // a special register in an asm with operands (%% is a literal %): an SM id is a small number
  unsigned smid;
  asm("mov.u32 %0, %%smid;" : "=r"(smid));
  if (smid >= 1024) o[9] = -1;
  scaled[i] = ldexp(1.5, (i - 32) * 40);
  ticks[i] = (unsigned long long)clock64();
}

int main() {
  unsigned long long in[N], slots[N], ticks[N];
  long long out[N * COLS];
  double scaled[N];
  int count = 0;
  for (int i = 0; i < N; i++) in[i] = i == 0 ? 0ULL : (0x9e3779b97f4a7c15ULL * (unsigned long long)i) >> (i % 61);
  unsigned long long *din, *dslots, *dticks;
  long long *dout;
  double *dscaled;
  int *dcount;
  cudaMalloc(&din, sizeof(in));
  cudaMalloc(&dslots, sizeof(slots));
  cudaMalloc(&dticks, sizeof(ticks));
  cudaMalloc(&dout, sizeof(out));
  cudaMalloc(&dscaled, sizeof(scaled));
  cudaMalloc(&dcount, sizeof(count));
  cudaMemcpy(din, in, sizeof(in), cudaMemcpyHostToDevice);
  cudaMemset(dslots, 0, sizeof(slots));
  cudaMemset(dcount, 0, sizeof(count));
  kern<100><<<1, N>>>(din, dout, dscaled, dslots, dcount, 1, dticks);
  cudaMemcpy(out, dout, sizeof(out), cudaMemcpyDeviceToHost);
  cudaMemcpy(scaled, dscaled, sizeof(scaled), cudaMemcpyDeviceToHost);
  cudaMemcpy(slots, dslots, sizeof(slots), cudaMemcpyDeviceToHost);
  cudaMemcpy(&count, dcount, sizeof(count), cudaMemcpyDeviceToHost);
  cudaError_t err = cudaGetLastError();

  int bad = count == -N ? 0 : 1;
  const unsigned table[4] = {3, 5, 7, 11};
  for (int i = 0; i < N; i++) {
    unsigned long long v = in[i];
    int lead = 0, first = 0;
    while (lead < 64 && !(v >> (63 - lead) & 1)) lead++;
    for (int b = 0; b < 64 && !first; b++)
      if (v >> b & 1) first = b + 1;
    unsigned s = (unsigned)i & 31u;
    const long long *o = out + i * COLS;
    const long long want[COLS] = {lead,
                                  first,
                                  (long long)(unsigned)(v >> s),
                                  (long long)(unsigned)((v << s) >> 32),
                                  (long long)(table[i & 3] + 101),
                                  i & 1 ? 1607 : 2900,
                                  (long long)~0ULL,
                                  0,
                                  1,
                                  6553492};
    for (int c = 0; c < COLS; c++) bad += o[c] != want[c];
    bad += slots[i] != v;
    bad += scaled[i] != std::ldexp(1.5, (i - 32) * 40);
  }
  printf("wide bits: %s, %d mismatches\n", err == cudaSuccess ? "no error" : cudaGetErrorString(err), bad);
  return 0;
}
