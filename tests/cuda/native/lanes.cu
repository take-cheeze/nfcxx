// The vector operations that kernels written by hand use (lib/cuda/cpu/native/lanes.h), on the device against the host
// (tests/cuda/cpu/run.sh, tests/cuda/hexagon/run.sh). The kernel `lanes` does nothing as compiled code: lanes_kernel.c has it by
// hand, with the operations of lanes_ops.h, and lanes_expect.c has the same on the host with plain loops. On a Hexagon DSP the
// device's side is the vector unit, and every bit has to be the same.
#include <cuda_runtime.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

extern "C" void lanes_expect(const unsigned short *a, const unsigned short *b, const unsigned short *c, const unsigned *w, unsigned short *out, float *fout);
constexpr int kBlocks = 256, NL = 128, kHalves = 25, kFloats = 7, N = kBlocks * NL;

__global__ void lanes(const unsigned short *a, const unsigned short *b, const unsigned short *c, const unsigned *w, unsigned short *out, float *fout) {}

static unsigned short half(int block) {
  for (;;) {
    unsigned short h = (unsigned short)(rand() ^ (rand() << 8));
    if (((h >> 10) & 31) == 31) continue;                                      // finite
    if (block % 4 == 1) h = (unsigned short)((h & 0x83ff) | ((9 + rand() % 13) << 10));   // moderate sizes
    if (block % 4 == 2) h = (unsigned short)(0x8000 | (h & 0x3ff) | ((rand() % 19) << 10));   // from -16 to 0
    if (block % 4 == 3 && rand() % 4 == 0) h &= 0x8000;                        // some zeros
    return h;
  }
}

int main() {
  int n = 0;
  if (cudaGetDeviceCount(&n) != cudaSuccess || n == 0) return 77;
  std::vector<unsigned short> a(N), b(N), c(N), out(kHalves * N), want(kHalves * N);
  std::vector<unsigned> w(4 * kBlocks);
  std::vector<float> fout(kFloats * N), fwant(kFloats * N);
  srand(11);
  for (int i = 0; i < N; i++) { a[i] = half(i / NL); b[i] = half(i / NL); c[i] = half(2); }
  for (int i = 0; i < 4 * kBlocks; i++) w[i] = (unsigned)rand() ^ ((unsigned)rand() << 16);
  for (int k = 0; k < kBlocks; k++) lanes_expect(&a[k * NL], &b[k * NL], &c[k * NL], &w[4 * k], &want[kHalves * k * NL], &fwant[kFloats * k * NL]);
  unsigned short *da, *db, *dc, *dout;
  unsigned *dw;
  float *dfout;
  cudaMalloc(&da, 2 * N); cudaMalloc(&db, 2 * N); cudaMalloc(&dc, 2 * N); cudaMalloc(&dw, 16 * kBlocks);
  cudaMalloc(&dout, 2 * kHalves * N); cudaMalloc(&dfout, 4 * kFloats * N);
  cudaMemcpy(da, a.data(), 2 * N, cudaMemcpyHostToDevice); cudaMemcpy(db, b.data(), 2 * N, cudaMemcpyHostToDevice);
  cudaMemcpy(dc, c.data(), 2 * N, cudaMemcpyHostToDevice); cudaMemcpy(dw, w.data(), 16 * kBlocks, cudaMemcpyHostToDevice);
  cudaMemset(dout, 0xee, 2 * kHalves * N);
  lanes<<<kBlocks, NL>>>(da, db, dc, dw, dout, dfout);
  cudaMemcpy(out.data(), dout, 2 * kHalves * N, cudaMemcpyDeviceToHost);
  cudaMemcpy(fout.data(), dfout, 4 * kFloats * N, cudaMemcpyDeviceToHost);
  static const char *names[kHalves] = {"splat", "quads", "and", "or", "andn", "not", "gt", "eq16", "mux", "mux 2", "any", "neg", "add16", "sub", "fma", "mul",
                                       "float sum", "ex2", "ex2 of any half", "f2h", "floats in the lanes' order", "rcp", "rcp from the table",
                                       "chain", "sum of chain"};
  static const char *fnames[kFloats] = {"float of half", "product", "product and sum", "quarter", "half of a quarter's sum", "quarter rotated",
                                        "quarter by small numbers"};
  int bad = 0;
  for (int op = 0; op < kHalves; op++) {
    int wrong = 0, first = -1;
    for (int k = 0; k < kBlocks; k++)
      for (int i = 0; i < NL; i++) {
        const int at = (kHalves * k + op) * NL + i;
        if (out[at] != want[at]) { if (first < 0) first = at; wrong++; }
      }
    if (wrong) {
      const int k = first / (kHalves * NL), i = first % NL;
      std::printf("FAIL %s: %d of %d wrong; block %d lane %d: a %04x b %04x c %04x gives %04x, not %04x\n", names[op], wrong, N, k, i, a[k * NL + i], b[k * NL + i],
                  c[k * NL + i], out[first], want[first]);
      bad++;
    }
  }
  for (int op = 0; op < kFloats; op++) {
    int wrong = 0;
    for (int k = 0; k < kBlocks; k++) wrong += std::memcmp(&fout[(kFloats * k + op) * NL], &fwant[(kFloats * k + op) * NL], 4 * NL) != 0;
    if (wrong) { std::printf("FAIL %s: %d of %d blocks wrong\n", fnames[op], wrong, kBlocks); bad++; }
  }
  std::printf("%s the vector operations of kernels written by hand: %d of %d differ from the host's\n", bad || cudaGetLastError() != cudaSuccess ? "FAIL" : "ok  ", bad,
              kHalves + kFloats);
  return bad != 0;
}
