// A kernel with one exception of each kind at a known instruction, for the detector and
// the static analysis (tests/fpx-static/run.sh). Inputs come from memory, so the compiler
// cannot fold them: in[0] = 0, in[1] = in[2] = 1e30, in[3] = 1e-40 (subnormal).
//   out[0] = rcp(0)          MUFU.RCP: DIV0 (and +inf)
//   out[1] = 1e30 * 1e30     FMUL: INF (overflow of finite operands, the omega term)
//   out[2] = inf - inf       FADD: NaN
//   out[3] = rsqrt(1e-40)    MUFU.RSQ: INF from a subnormal operand flushed to zero, the
//                            case the paper's model leaves out (Section VII, histo)
#include <cstdio>

__global__ void exceptions(const float *in, float *out) {
  float r, q;
  asm("rcp.approx.ftz.f32 %0, %1;" : "=f"(r) : "f"(in[0]));
  out[0] = r;
  float x = in[1] * in[1], y = in[2] * in[2];
  out[1] = x;
  out[2] = __fsub_rn(x, y); // not contracted into an FFMA, whose exact product is finite
  asm("rsqrt.approx.ftz.f32 %0, %1;" : "=f"(q) : "f"(in[3]));
  out[3] = q;
}

int main() {
  const float in[4] = {0.0f, 1e30f, 1e30f, 1e-40f};
  float *din, *dout, out[4];
  cudaMalloc(&din, sizeof in);
  cudaMalloc(&dout, sizeof out);
  cudaMemcpy(din, in, sizeof in, cudaMemcpyHostToDevice);
  exceptions<<<1, 1>>>(din, dout);
  cudaMemcpy(out, dout, sizeof out, cudaMemcpyDeviceToHost);
  printf("rcp(0) = %g, 1e30*1e30 = %g, inf-inf = %g, rsqrt(1e-40) = %g\n", out[0], out[1],
         out[2], out[3]);
  return cudaGetLastError() != cudaSuccess;
}
