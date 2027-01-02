// atan2f, asinf, acosf, tanf and fmodf in a kernel, against the host's double libm (FlashSfM calls them). fmodf is exact;
// the others are computed in double and rounded once, so the bound of 1 ulp against the double reference is loose.
// Under -use_fast_math atan2f, asinf and acosf are computed in float, with the approximate square root and division: 5 ulp, subnormals
// flushed.
// tanf has sinf's argument reduction: tested up to 1e6. Signed zeros, infinities, NaN and out-of-domain values are
// among the edges.
#include <cuda_runtime.h>
#include <float.h>
#include <math.h>
#include <stdio.h>

enum { NR = 1 << 20, NE = 17, N = NR + NE * NE };

__global__ void mode(int *fast) {
#ifdef __USE_FAST_MATH__
  *fast = 1;
#else
  *fast = 0;
#endif
}

static float ftz(float v) { return fabsf(v) < FLT_MIN ? copysignf(0.0f, v) : v; }

__global__ void kernel(const float *x, const float *y, float *o) {
  for (int i = blockIdx.x * blockDim.x + threadIdx.x; i < N; i += gridDim.x * blockDim.x) {
    o[i] = atan2f(y[i], x[i]);
    o[N + i] = asinf(x[i]);
    o[2 * N + i] = acosf(x[i]);
    o[3 * N + i] = tanf(x[i]);
    o[4 * N + i] = fmodf(x[i], y[i]);
  }
}

static unsigned rng = 12345u;
static unsigned word() { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }

/* ulp distance of got from the double reference; 0 for a NaN with a NaN; a zero must have the reference's sign */
static double ulps(float got, double ref) {
  if (isnan(ref)) return isnan(got) ? 0.0 : 1e30;
  if (isinf(ref)) return got == (float)ref ? 0.0 : 1e30;
  float r = (float)ref;
  if (got == r) return ref == 0.0 && signbit(got) != signbit(r) ? 1e30 : 0.0;
  float u = nextafterf(fabsf(r), INFINITY) - fabsf(r);
  return fabs((double)got - ref) / (double)u;
}

int main() {
  static float x[N], y[N], o[5 * N];
  const float edges[NE] = {0.0f, -0.0f, 1.0f, -1.0f, 0.5f, -2.5f, 1.0000001f, -1.0000001f, INFINITY, -INFINITY, NAN,
                           1.5707964f, 3.1415927f, 1e-45f, -1e-40f, 3e38f, 7.0f};
  for (int i = 0; i < N; i++) {
    if (i >= NR) { x[i] = edges[(i - NR) / NE]; y[i] = edges[(i - NR) % NE]; continue; }
    // a quarter of each: [-1, 1] (asinf, acosf), [-20000, 20000], [-1e6, 1e6], and any bits (a divisor of any size)
    const float f = (float)(int)word() / 2147483648.0f;
    x[i] = f * (i % 4 == 0 ? 1.0f : i % 4 == 1 ? 20000.0f : 1e6f);
    y[i] = (float)(int)word() / 2147483648.0f * 100.0f;
    if (i % 4 == 3) { union { unsigned u; float f; } a = {word()}, b = {word()}; x[i] = a.f; y[i] = b.f; }
  }
  float *dx, *dy, *dout;
  cudaMalloc(&dx, sizeof x); cudaMalloc(&dy, sizeof y); cudaMalloc(&dout, sizeof o);
  cudaMemcpy(dx, x, sizeof x, cudaMemcpyHostToDevice);
  cudaMemcpy(dy, y, sizeof y, cudaMemcpyHostToDevice);
  kernel<<<4096, 256>>>(dx, dy, dout);
  cudaMemcpy(o, dout, sizeof o, cudaMemcpyDeviceToHost);
  int *dfast, fast = 0;
  cudaMalloc(&dfast, sizeof fast);
  mode<<<1, 1>>>(dfast);
  cudaMemcpy(&fast, dfast, sizeof fast, cudaMemcpyDeviceToHost);
  const cudaError_t err = cudaGetLastError();
  const char *names[5] = {"atan2f", "asinf", "acosf", "tanf", "fmodf"};
  double worst[5] = {0};
  int bad = 0;
  for (int i = 0; i < N; i++) {
    const double a = fast ? ftz(x[i]) : x[i], b = fast ? ftz(y[i]) : y[i];
    const double ref[5] = {atan2(b, a), asin(a), acos(a), tan(a), (double)fmodf(x[i], y[i])};
    for (int f = 0; f < 5; f++) {
      if (f == 3 && fabs(a) > 1e6 && !isinf(a)) continue;  // beyond the reduction's tested range
      if (fast && f == 4 && (fabsf(x[i]) < FLT_MIN || fabsf(y[i]) < FLT_MIN)) continue;  // fmodf is on the bits
      if (fast && f < 4 && fabs(ref[f]) < FLT_MIN && fabsf(o[f * N + i]) < FLT_MIN) continue;
      const double u = ulps(o[f * N + i], ref[f]);
      if (u > worst[f]) worst[f] = u;
      if (u > (f == 4 ? 0.0 : fast && f < 3 ? 5.0 : 1.0) && bad++ < 5) printf("%s(%a, %a) = %a, want %a\n", names[f], x[i], y[i], o[f * N + i], ref[f]);
    }
  }
  for (int f = 0; f < 5; f++) printf("%s %g ulp; ", names[f], worst[f]);
  printf("\nmath_inverse: %s, %d mismatches\n", cudaGetErrorString(err), bad);
  return bad != 0;
}
