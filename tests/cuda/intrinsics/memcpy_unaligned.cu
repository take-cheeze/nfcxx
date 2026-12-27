// memcpy between a scalar and bytes at any address: the GPU faults on a 4-byte access that is not aligned to 4 (ggml's block_q5_0 has its
// 4 bytes of high bits at offset 2).
#include <cuda_runtime.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

struct Block { uint16_t d; uint8_t qh[4]; uint8_t qs[16]; };
struct Pair { float a; short b; signed char c; };

__global__ void k(unsigned char *o, const Block *b, const unsigned char *raw) {
  const int i = threadIdx.x;
  uint32_t qh;
  memcpy(&qh, b[i].qh, sizeof qh);
  float f;
  memcpy(&f, raw + 27 * i + 1, sizeof f);
  double d;
  memcpy(&d, raw + 27 * i + 5, sizeof d);
  Pair p;
  memcpy(&p, raw + 27 * i + 13, sizeof p);
  int64_t l;
  memcpy(&l, raw + 27 * i + 17, sizeof l);
  qh += 0x01020304u;
  f += 1.0f;
  d *= 2.0;
  l -= 5;
  p.a += 0.5f;
  p.b++;
  p.c--;
  memcpy(o + 35 * i + 1, &qh, sizeof qh);
  memcpy(o + 35 * i + 5, &f, sizeof f);
  memcpy(o + 35 * i + 9, &d, sizeof d);
  memcpy(o + 35 * i + 17, &l, sizeof l);
  memcpy(o + 35 * i + 25, &p.a, sizeof p.a);
  memcpy(o + 35 * i + 29, &p.b, sizeof p.b);
  memcpy(o + 35 * i + 31, &p.c, sizeof p.c);
}

int main() {
  const int n = 16;
  unsigned char *o, *raw;
  Block *b;
  cudaMallocManaged(&o, 35 * n + 8);
  cudaMallocManaged(&raw, 27 * n + 16);
  cudaMallocManaged(&b, n * sizeof(Block));
  memset(o, 0, 35 * n + 8);
  for (int i = 0; i < 27 * n + 16; i++) raw[i] = (unsigned char)(i * 37 % 120);  // no NaN: the top bytes are small
  for (int i = 0; i < n; i++) for (int j = 0; j < 4; j++) b[i].qh[j] = (unsigned char)(i * 59 + j * 83);
  k<<<1, n>>>(o, b, raw);
  const cudaError_t e = cudaDeviceSynchronize();
  if (e != cudaSuccess) { printf("memcpy unaligned: %s\n", cudaGetErrorString(e)); return 1; }
  int bad = 0;
  for (int i = 0; i < n; i++) {
    unsigned char w[35] = {};
    uint32_t qh; float f; double d; Pair p; int64_t l;
    memcpy(&qh, b[i].qh, 4); memcpy(&f, raw + 27 * i + 1, 4); memcpy(&d, raw + 27 * i + 5, 8); memcpy(&p, raw + 27 * i + 13, sizeof p); memcpy(&l, raw + 27 * i + 17, 8);
    qh += 0x01020304u; f += 1.0f; d *= 2.0; l -= 5; p.a += 0.5f; p.b++; p.c--;
    memcpy(w + 1, &qh, 4); memcpy(w + 5, &f, 4); memcpy(w + 9, &d, 8); memcpy(w + 17, &l, 8); memcpy(w + 25, &p.a, 4); memcpy(w + 29, &p.b, 2); memcpy(w + 31, &p.c, 1);
    bad += memcmp(w, o + 35 * i, 35) != 0;
  }
  printf("memcpy unaligned: no error, %d wrong\n", bad);
  return bad != 0;
}
