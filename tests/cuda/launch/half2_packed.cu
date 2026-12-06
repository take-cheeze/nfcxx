// half2 arithmetic on the packed word: the device prelude keeps a half2 as one 32-bit value and its operations are the
// target's f16x2 instructions (add.f16x2, mul.f16x2, fma.rn.f16x2, cvt.rn.f16x2.f32). The lanes keep their order (x
// low), a lane write after a packed operation reads back, and each result is checked against the host's half values.
#include <cuda_runtime.h>
#include <cuda_fp16.h>
#include <stdio.h>

#define NOUT 15

__global__ void kern(const half2 *a, const half2 *b, const float *f, half2 *out, float *fout) {
  const int i = threadIdx.x;
  const half2 x = a[i], y = b[i];
  half2 *o = out + NOUT * i;
  o[0] = __hadd2(x, y);
  o[1] = __hsub2(x, y);
  o[2] = __hmul2(x, y);
#ifdef __CUDA_ARCH__
  o[3] = __hfma2(x, y, x);   // cuda_fp16.h declares it for device code only (the host copy keeps the kernel's body)
#endif
  half2 acc = make_half2(0.0f, 0.0f);
  acc += x * y;                 // operators: the flash attention accumulation
  acc *= make_half2(0.5f, 2.0f);
  o[4] = acc;
  o[5] = -x;
  o[6] = make_half2(f[i], 2.0f * f[i]);
  o[7] = __float22half2_rn(make_float2(f[i], -f[i]));
  o[8] = __half2half2(__high2half(x));
  o[9] = __lows2half2(x, y);
  o[10] = __highs2half2(x, y);
  o[11] = __halves2half2(__low2half(y), __high2half(x));
  half2 p = x - y;
  p.y = __float2half(__low2float(p) + __high2float(p));   // a lane write into a packed value
  o[12] = p + y;
  o[13] = x / y;
  half2 s = x;
  s -= y;
  o[14] = s;
  const float2 t = __half22float2(x * y);
  fout[2 * i + 0] = t.x;
  fout[2 * i + 1] = t.y;
}

static float h(half v) { return __half2float(v); }

int main() {
  const int n = 8;
  half2 ha[n], hb[n];
  float hf[n];
  for (int i = 0; i < n; i++) {
    ha[i] = __halves2half2(__float2half(0.5f * i - 1.5f), __float2half(3.0f - 0.25f * i));
    hb[i] = __halves2half2(__float2half(0.25f * i + 1.0f), __float2half(-2.0f + 0.5f * i + (i == 4 ? 0.5f : 0.0f)));
    hf[i] = 0.125f * i - 0.5f;
  }
  half2 *da, *db, *dout;
  float *df, *dfout;
  cudaMalloc(&da, sizeof ha); cudaMalloc(&db, sizeof hb); cudaMalloc(&df, sizeof hf);
  cudaMalloc(&dout, NOUT * n * sizeof(half2)); cudaMalloc(&dfout, 2 * n * sizeof(float));
  cudaMemcpy(da, ha, sizeof ha, cudaMemcpyHostToDevice);
  cudaMemcpy(db, hb, sizeof hb, cudaMemcpyHostToDevice);
  cudaMemcpy(df, hf, sizeof hf, cudaMemcpyHostToDevice);
  kern<<<1, n>>>(da, db, df, dout, dfout);
  half2 out[NOUT * n];
  float fout[2 * n];
  cudaMemcpy(out, dout, sizeof out, cudaMemcpyDeviceToHost);
  cudaMemcpy(fout, dfout, sizeof fout, cudaMemcpyDeviceToHost);
  int bad = 0;
  for (int i = 0; i < n; i++) {
    const float ax = h(__low2half(ha[i])), ay = h(__high2half(ha[i]));
    const float bx = h(__low2half(hb[i])), by = h(__high2half(hb[i]));
    const float want[NOUT][2] = {
      {ax + bx, ay + by}, {ax - bx, ay - by}, {ax * bx, ay * by}, {ax * bx + ax, ay * by + ay},
      {ax * bx * 0.5f, ay * by * 2.0f}, {-ax, -ay}, {hf[i], 2.0f * hf[i]}, {hf[i], -hf[i]}, {ay, ay}, {ax, bx},
      {ay, by}, {bx, ay}, {(ax - bx) + bx, (ax - bx) + (ay - by) + by}, {ax / bx, ay / by}, {ax - bx, ay - by},
    };
    for (int k = 0; k < NOUT; k++) {
      const half2 r = out[NOUT * i + k];
      // the expected values are exact in half, except the quotient, which is rounded once
      const float wx = h(__float2half(want[k][0])), wy = h(__float2half(want[k][1]));
      if (h(__low2half(r)) != wx || h(__high2half(r)) != wy) {
        if (bad < 8) printf("lane %d out %d: (%g, %g), want (%g, %g)\n", i, k, h(__low2half(r)), h(__high2half(r)), wx, wy);
        bad++;
      }
    }
    bad += fout[2 * i + 0] != ax * bx;
    bad += fout[2 * i + 1] != ay * by;
  }
  printf("half2 packed: %s, %d mismatches\n", cudaGetErrorString(cudaGetLastError()), bad);
  return bad != 0;
}
