// The C library in device code on a processor and a DSP: its math in both precisions, the functions on strings and memory, the
// heap (malloc, free, new, delete), and the rest of CUDA's integer, conversion and atomic functions. The host computes what
// it expects with its own C library; a DSP's differs in the last bits. Prints "library: 0 wrong".
#include <cuda_runtime.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ND 46
#define NF 44
#define NI 40

// (sums, not products and sums: a device may fuse those, and a value at a tie then rounds the other way)
__host__ __device__ inline double dval(int k, double x) {
  int e = 0;
  double ip = 0;
  switch (k) {
    case 0: return exp(x);
    case 1: return exp2(x);
    case 2: return expm1(x);
    case 3: return log(x);
    case 4: return log2(x);
    case 5: return log10(x);
    case 6: return log1p(x);
    case 7: return sin(x);
    case 8: return cos(x);
    case 9: return tan(x);
    case 10: return asin(x / 16);
    case 11: return acos(x / 16);
    case 12: return atan(x);
    case 13: return sinh(x);
    case 14: return cosh(x);
    case 15: return tanh(x);
    case 16: return asinh(x);
    case 17: return acosh(x + 1);
    case 18: return atanh(x / 16);
    case 19: return cbrt(x);
    case 20: return erf(x / 4);
    case 21: return erfc(x / 4);
    case 22: return lgamma(x);
    case 23: return tgamma(x);
    case 24: return fabs(-x);
    case 25: return floor(x + x + x - 7);
    case 26: return ceil(x + x + x - 7);
    case 27: return rint(x + x + x - 7);
    case 28: return nearbyint(x + x + x + x + x - 9);
    case 29: return logb(x * 100);
    case 30: return atan2(x, 2.5);
    case 31: return hypot(x, 2.5);
    case 32: return fmod(x * 7, 2.5);
    case 33: return copysign(x, -2.5);
    case 34: return fmin(x, 2.5) + fmax(x, 2.5);
    case 35: return fdim(x, 2.5);
    case 36: return remainder(x * 7, 2.5);
    case 37: return nextafter(x, 100.0) - x;
    case 38: return fma(x, x, -x * x);
    case 39: return scalbn(x, 5) + ilogb(x * 100);
    case 40: return frexp(x * 100, &e) + e;
    case 41: return modf(x + x + x - 7, &ip) + 10 * ip;
    case 42: return (double)(lround(x + x + x - 7) + 10 * llround(x + x + x + x + x - 9) + 100 * lrint(x + x + x - 7) + 1000 * llrint(x + x + x + x + x - 9));
    case 43: return signbit(-x) + 2 * signbit(x);
    case 44: return pow(x, 1.5) + sqrt(x) + round(x + x + x - 7) + trunc(x + x + x - 7);
    default: return ldexp(x, 3);
  }
}
__host__ __device__ inline float fval(int k, float x) {
  int e = 0;
  float ip = 0;
  switch (k) {
    case 0: return expf(x);
    case 1: return exp2f(x);
    case 2: return expm1f(x);
    case 3: return logf(x);
    case 4: return log2f(x);
    case 5: return log10f(x);
    case 6: return log1pf(x);
    case 7: return sinf(x);
    case 8: return cosf(x);
    case 9: return tanf(x);
    case 10: return asinf(x / 16);
    case 11: return acosf(x / 16);
    case 12: return atanf(x);
    case 13: return sinhf(x);
    case 14: return coshf(x);
    case 15: return tanhf(x);
    case 16: return asinhf(x);
    case 17: return acoshf(x + 1);
    case 18: return atanhf(x / 16);
    case 19: return cbrtf(x);
    case 20: return erff(x / 4);
    case 21: return erfcf(x / 4);
    case 22: return lgammaf(x);
    case 23: return tgammaf(x);
    case 24: return fabsf(-x);
    case 25: return floorf(x + x + x - 7);
    case 26: return ceilf(x + x + x - 7);
    case 27: return rintf(x + x + x - 7);
    case 28: return logbf(x * 100);
    case 29: return atan2f(x, 2.5f);
    case 30: return hypotf(x, 2.5f);
    case 31: return fmodf(x * 7, 2.5f);
    case 32: return copysignf(x, -2.5f);
    case 33: return fminf(x, 2.5f) + fmaxf(x, 2.5f);
    case 34: return fdimf(x, 2.5f);
    case 35: return remainderf(x * 7, 2.5f);
    case 36: return (nextafterf(x, 100.0f) - x) * 1e6f;
    case 37: return scalbnf(x, 5) + ilogbf(x * 100);
    case 38: return frexpf(x * 100, &e) + e;
    case 39: return modff(x + x + x - 7, &ip) + 10 * ip;
    case 40: return (float)(lroundf(x + x + x - 7) + 10 * llroundf(x + x + x + x + x - 9) + 100 * lrintf(x + x + x - 7) + 1000 * llrintf(x + x + x + x + x - 9));
    case 41: return powf(x, 1.5f) + sqrtf(x) + roundf(x + x + x - 7) + truncf(x + x + x - 7);
    case 42: return ldexpf(x, 3);
    default: return fmaf(x, x, 1.0f);
  }
}
// (the overloads of the double names for a float)
__device__ float fover(float x) { return sin(x) + exp(x / 8) + log(x) + floor(x) + fabs(-x) + atan2(x, 2.0f) + fmin(x, 1.0f) + cbrt(x); }

struct Node { int v; Node *next; };
__global__ void k_math(double *d, float *f, float *o, int n) {
  const int i = blockIdx.x * blockDim.x + threadIdx.x;
  if (i >= n) return;
  const double x = 0.05 * i + 0.3;
  for (int k = 0; k < ND; k++) d[k * n + i] = dval(k, x);
  for (int k = 0; k < NF; k++) f[k * n + i] = fval(k, (float)x);
  o[i] = fover((float)x);
}
__global__ void k_cuda(double *d, int *q, int n) {
  const int i = blockIdx.x * blockDim.x + threadIdx.x;
  if (i >= n) return;
  const double x = 0.05 * i + 0.3;
  const float xf = (float)x;
  double s, c;
  float sf, cf;
  double *r = d + 32 * i;
  r[0] = rsqrt(x), r[1] = rcbrt(x), r[2] = sinpi(x), r[3] = cospi(x), r[4] = exp10(x / 4), r[5] = fdivide(x, 3.0), r[6] = normcdf(x - 3);
  sincos(x, &s, &c), r[7] = s + 2 * c;
  sincospi(x, &s, &c), r[8] = s + 2 * c;
  r[9] = rcbrtf(xf), r[10] = sinpif(xf), r[11] = cospif(xf), r[12] = exp10f(xf / 4), r[13] = fdividef(xf, 3.0f), r[14] = normcdff(xf - 3);
  sincosf(xf, &sf, &cf), r[15] = sf + 2 * cf;
  sincospif(xf, &sf, &cf), r[16] = sf + 2 * cf;
  r[17] = __dadd_rn(x, 1.0) + __dsub_rn(x, 0.25) + __dmul_rn(x, x) + __ddiv_rn(x, 3.0) + __fma_rn(x, x, 1.0) + __dsqrt_rn(x) + __drcp_rn(x);
  r[18] = __longlong_as_double(__double_as_longlong(x)) + __hiloint2double(__double2hiint(x), __double2loint(x));
  r[19] = __double2float_rn(x) + __int2double_rn(i) + __uint2double_rn((unsigned)i) + __ll2double_rn(-(long long)i) + __ull2double_rn((unsigned long long)i << 40);
  r[20] = __int2float_rn(i) + __uint2float_rn((unsigned)i) + __ll2float_rn(-(long long)i) + __ull2float_rn((unsigned long long)i);
  r[21] = sinpi((double)(i - 100)) + cospi(i * 0.5);   // exact at whole and half numbers
  // the inverses, by what their functions make of them, and the rest of CUDA's math
  const double y = (i - 100) / 101.0, qq = exp(-0.3 * i), pp = (i + 0.5) / 200;
  r[22] = erf(erfinv(y)) - y, r[23] = erfc(erfcinv(qq)) / qq - 1, r[24] = normcdf(normcdfinv(pp)) - pp;
  r[25] = erfcx(x), r[26] = erfcx(30.0 + i) * (30.0 + i);
  r[27] = j0(x) + 2 * j1(x) + 3 * y0(x) + 4 * y1(x) + 5 * jn(3, x) + 6 * yn(2, x);
  r[28] = erf((double)erfinvf((float)y)) - (float)y + erfc((double)erfcinvf((float)pp)) - (float)pp + normcdf((double)normcdfinvf((float)pp)) - (float)pp;
  r[29] = erfcxf(xf) + j0f(xf) + j1f(xf) + y0f(xf) + y1f(xf) + jnf(2, xf) + ynf(3, xf);
  r[30] = erfinv(0.0) + erfcinv(1.0) + normcdfinv(0.5) + (erfinv(1.0) > 1e300) + (erfcinv(2.0) < -1e300) + (erfinv(2.0) != erfinv(2.0));
  r[31] = 0;
  int *t = q + NI * i;
  const int a = i * 2654435 - 77777, b = 12345 - i * 7919;
  const unsigned ua = (unsigned)a, ub = (unsigned)b;
  const long long la = (long long)a * 1000003 - 5, lb = (long long)b * 998244353 + 11;
  int m = 0;
  t[m++] = (int)__brev(ua), t[m++] = (int)(__brevll((unsigned long long)la) >> 13), t[m++] = __mulhi(a, b), t[m++] = (int)__umulhi(ua, ub);
  t[m++] = (int)__mul64hi(la, lb), t[m++] = (int)__umul64hi((unsigned long long)la, (unsigned long long)lb), t[m++] = __rhadd(a, b);
  t[m++] = (int)__uhadd(ua, ub), t[m++] = (int)__urhadd(ua, ub), t[m++] = (int)__sad(a, b, 3u), t[m++] = (int)__usad(ua, ub, 3u);
  t[m++] = (int)__umul24(ua, ub), t[m++] = (int)umin(ua, ub), t[m++] = (int)umax(ua, ub), t[m++] = (int)llmin(la, lb), t[m++] = (int)(llmax(la, lb) >> 20);
  t[m++] = (int)ullmin((unsigned long long)la, (unsigned long long)lb), t[m++] = (int)(ullmax((unsigned long long)la, (unsigned long long)lb) >> 20);
  t[m++] = __double2int_rz(-x * 9), t[m++] = (int)__double2uint_rz(x * 9), t[m++] = (int)__double2ll_rz(-x * 1e10), t[m++] = (int)(__double2ull_rz(x * 1e10) >> 3);
  t[m++] = (int)(__float2ull_rz(xf * 1e9f) >> 3), t[m++] = __float2int_rd(-xf * 9), t[m++] = __float2int_ru(-xf * 9);
  t[m++] = (int)labs((long)la % 1000) + (int)llabs(lb % 1000) + abs(a % 1000);
  // strings and memory
  char buf[24], buf2[24];
  const char *word = (i & 1) ? "hexagon" : "processor";
  memset(buf, 0, sizeof buf);
  memcpy(buf, word, strlen(word) + 1);
  memmove(buf + 2, buf, 12);   // (the ranges overlap)
  memcpy(buf2, buf, sizeof buf);
  buf2[5] ^= (char)(i & 2);
  t[m++] = (int)strlen(buf), t[m++] = memcmp(buf, buf2, sizeof buf), t[m++] = strcmp(buf + 2, word), t[m++] = strcmp(word, "micro");
  t[m++] = strncmp(buf + 2, "processing", 7), t[m++] = buf[0] * 256 + buf[9];
  // the heap: a list of nodes of its own, and an array
  Node *head = 0;
  for (int j = 0; j < 5 + i % 4; j++) {
    Node *nd = j & 1 ? new Node : (Node *)malloc(sizeof(Node));
    nd->v = i + j, nd->next = head, head = nd;
  }
  int sum = 0, count = 0;
  while (head) {
    Node *nx = head->next;
    sum += head->v, count++;
    if ((count + (5 + i % 4)) & 1) delete head; else free(head);
    head = nx;
  }
  int *arr = new int[i % 50 + 1];
  for (int j = 0; j <= i % 50; j++) arr[j] = j * i;
  t[m++] = sum, t[m++] = count, t[m++] = arr[i % 50];
  delete[] arr;
  t[m++] = (int)__popc(__activemask()) > 0;
  while (m < NI) t[m++] = 0;
}
__global__ void k_atomic(int *w, unsigned *u, unsigned long long *l, long long *s, double *d, float *f, int n) {
  const int i = blockIdx.x * blockDim.x + threadIdx.x;
  if (i >= n) return;
  atomicXor(&w[0], 1 << (i % 31));
  atomicXor(&u[0], (unsigned)i * 2654435761u);
  atomicXor(&l[0], (unsigned long long)i * 0x9e3779b97f4a7c15ull);
  atomicInc(&u[1], 6u);
  atomicDec(&u[2], 6u);
  atomicMin(&s[0], (long long)(i - 50) << 33);
  atomicMax(&s[1], (long long)(i - 50) << 33);
  atomicAdd(&d[0], 0.5 * i);
  atomicExch(&f[i], (float)i + 0.5f);
  atomicExch(&s[2 + i], -(long long)i);
}

static int wrong = 0;
static void close_to(const char *what, int k, int i, double got, double want, double tol) {
  const double err = fabs(got - want), lim = tol * fabs(want) + tol;
  if (!(err <= lim) && !(isnan(got) && isnan(want))) {
    if (wrong++ < 12) printf("wrong: %s %d at %d: %.17g, expected %.17g\n", what, k, i, got, want);
  }
}

int main(int argc, char **argv) {
  const int n = 200;
  // a DSP's C library is another one: its results differ in the last bits
  const double dtol = argc > 1 ? atof(argv[1]) : 1e-13, ftol = argc > 2 ? atof(argv[2]) : 2e-6;
  double *d, *hd = (double *)malloc(ND * n * sizeof(double));
  float *f, *o, *hf = (float *)malloc((NF + 1) * n * sizeof(float));
  cudaMalloc(&d, ND * n * sizeof(double));
  cudaMalloc(&f, NF * n * sizeof(float));
  cudaMalloc(&o, n * sizeof(float));
  k_math<<<(n + 63) / 64, 64>>>(d, f, o, n);
  cudaMemcpy(hd, d, ND * n * sizeof(double), cudaMemcpyDeviceToHost);
  cudaMemcpy(hf, f, NF * n * sizeof(float), cudaMemcpyDeviceToHost);
  cudaMemcpy(hf + NF * n, o, n * sizeof(float), cudaMemcpyDeviceToHost);
  for (int i = 0; i < n; i++) {
    const double x = 0.05 * i + 0.3;
    const float xf = (float)x;
    for (int k = 0; k < ND; k++) close_to("double", k, i, hd[k * n + i], dval(k, x), k == 38 ? 1e-9 : dtol);
    for (int k = 0; k < NF; k++) close_to("float", k, i, hf[k * n + i], fval(k, xf), ftol);
    close_to("float overloads", 0, i, hf[NF * n + i], sinf(xf) + expf(xf / 8) + logf(xf) + floorf(xf) + fabsf(-xf) + atan2f(xf, 2.0f) + fminf(xf, 1.0f) + cbrtf(xf), 4 * ftol);
  }

  double *c, *hc = (double *)malloc(32 * n * sizeof(double));
  int *q, *hq = (int *)malloc(NI * n * sizeof(int));
  cudaMalloc(&c, 32 * n * sizeof(double));
  cudaMalloc(&q, NI * n * sizeof(int));
  k_cuda<<<(n + 63) / 64, 64>>>(c, q, n);
  cudaMemcpy(hc, c, 32 * n * sizeof(double), cudaMemcpyDeviceToHost);
  cudaMemcpy(hq, q, NI * n * sizeof(int), cudaMemcpyDeviceToHost);
  const double pi = 3.14159265358979323846;
  for (int i = 0; i < n; i++) {
    const double x = 0.05 * i + 0.3;
    const float xf = (float)x;
    const double *r = hc + 32 * i;
    const double want[22] = {
        1 / sqrt(x), 1 / cbrt(x), sin(pi * x), cos(pi * x), pow(10.0, x / 4), x / 3.0, 0.5 * erfc(-(x - 3) / sqrt(2.0)), sin(x) + 2 * cos(x),
        sin(pi * x) + 2 * cos(pi * x), 1 / cbrtf(xf), sin(pi * xf), cos(pi * xf), pow(10.0, xf / 4), xf / 3.0f, 0.5 * erfc(-((double)xf - 3) / sqrt(2.0)),
        sinf(xf) + 2 * cosf(xf), sin(pi * xf) + 2 * cos(pi * xf), (x + 1.0) + (x - 0.25) + x * x + x / 3.0 + fma(x, x, 1.0) + sqrt(x) + 1 / x, 2 * x,
        (float)x + 2.0 * i - i + ldexp((double)i, 40), (float)i + (float)i - (float)i + (float)i, (i & 1) ? 0.0 : (i / 2) % 2 ? -1.0 : 1.0};
    // (sin and cos of pi x lose what the product by pi loses: an absolute bound near their zeros)
    for (int k = 0; k < 22; k++) {
      const bool f32 = k >= 9 && k <= 16, zero = k == 2 || k == 3 || k == 8 || k == 10 || k == 11 || k == 16;
      const double tol = f32 ? ftol : dtol, err = fabs(r[k] - want[k]);
      if (zero ? !(err <= (f32 ? 4e-6 : 1e-12)) : !(err <= tol * fabs(want[k]) + tol)) {
        if (wrong++ < 12) printf("wrong: cuda math %d at %d: %.17g, expected %.17g\n", k, i, r[k], want[k]);
      }
    }
    {
      const double big = 30.0 + i, series = (1 - 0.5 / (big * big)) / sqrt(pi);
      const float j = (float)j0((double)xf) + (float)j1((double)xf) + (float)y0((double)xf) + (float)y1((double)xf) + (float)jn(2, (double)xf) + (float)yn(3, (double)xf);
      const double got[9] = {r[22], r[23], r[24], r[25], r[26], r[27], r[28], r[29], r[30]};
      const double exp_[9] = {0, 0, 0, exp(x * x) * erfc(x), series, j0(x) + 2 * j1(x) + 3 * y0(x) + 4 * y1(x) + 5 * jn(3, x) + 6 * yn(2, x), 0,
                              (float)(exp((double)xf * xf) * erfc((double)xf)) + j, 3.0};
      const double lim[9] = {1e-14, 1e-11, 1e-14, 1e-12 * exp_[3], 2e-6, 1e-9 * (1 + fabs(exp_[5])), 1e-6, 2e-5 * (1 + fabs(exp_[7])), 0};
      for (int k = 0; k < 9; k++)
        if (!(fabs(got[k] - exp_[k]) <= lim[k])) { if (wrong++ < 12) printf("wrong: inverse or Bessel %d at %d: %.17g, expected %.17g\n", k, i, got[k], exp_[k]); }
    }
    const int *t = hq + NI * i;
    const int a = i * 2654435 - 77777, b = 12345 - i * 7919;
    const unsigned ua = (unsigned)a, ub = (unsigned)b;
    const long long la = (long long)a * 1000003 - 5, lb = (long long)b * 998244353 + 11;
    const unsigned long long ula = (unsigned long long)la, ulb = (unsigned long long)lb;
    unsigned rev = 0;
    unsigned long long rev64 = 0;
    for (int j = 0; j < 32; j++) rev |= ((ua >> j) & 1u) << (31 - j);
    for (int j = 0; j < 64; j++) rev64 |= ((ula >> j) & 1ull) << (63 - j);
    char buf[24], buf2[24];
    const char *word = (i & 1) ? "hexagon" : "processor";
    memset(buf, 0, sizeof buf);
    memcpy(buf, word, strlen(word) + 1);
    memmove(buf + 2, buf, 12);
    memcpy(buf2, buf, sizeof buf);
    buf2[5] ^= (char)(i & 2);
    const auto sign = [](int v) { return v < 0 ? -1 : v > 0 ? 1 : 0; };
    const int links = 5 + i % 4;
    const int e[NI] = {
        (int)rev, (int)(rev64 >> 13), (int)(((long long)a * b) >> 32), (int)(((unsigned long long)ua * ub) >> 32),
        (int)(long long)(((__int128)la * lb) >> 64), (int)(unsigned long long)(((unsigned __int128)ula * ulb) >> 64), (int)(((long long)a + b + 1) >> 1),
        (int)(((unsigned long long)ua + ub) >> 1), (int)(((unsigned long long)ua + ub + 1) >> 1), (int)(3u + (a > b ? ua - ub : ub - ua)), (int)(3u + (ua > ub ? ua - ub : ub - ua)),
        (int)((ua & 0xffffffu) * (ub & 0xffffffu)), (int)(ua < ub ? ua : ub), (int)(ua > ub ? ua : ub), (int)(la < lb ? la : lb), (int)((la > lb ? la : lb) >> 20),
        (int)(ula < ulb ? ula : ulb), (int)((ula > ulb ? ula : ulb) >> 20),
        (int)(-(0.05 * i + 0.3) * 9), (int)(unsigned)(x * 9), (int)(long long)(-x * 1e10), (int)((unsigned long long)(x * 1e10) >> 3),
        (int)((unsigned long long)(xf * 1e9f) >> 3), (int)floorf(-xf * 9), (int)ceilf(-xf * 9),
        (int)labs((long)la % 1000) + (int)llabs(lb % 1000) + abs(a % 1000),
        (int)strlen(buf), sign(memcmp(buf, buf2, sizeof buf)), sign(strcmp(buf + 2, word)), sign(strcmp(word, "micro")),
        sign(strncmp(buf + 2, "processing", 7)), buf[0] * 256 + buf[9],
        links * i + links * (links - 1) / 2, links, (i % 50) * i, 1};
    for (int k = 0; k < 36; k++) {
      const bool cmp = k >= 27 && k <= 30;
      if (cmp ? sign(t[k]) != e[k] : t[k] != e[k]) {
        if (wrong++ < 12) printf("wrong: integer %d at %d: %d, expected %d\n", k, i, t[k], e[k]);
      }
    }
  }

  // the atomics that are loops of compare-and-swap, from all threads at once
  int *w;
  unsigned *u;
  unsigned long long *l;
  long long *s, hs[2 + n] = {0, 0};
  double *ad;
  float *af, haf[n];
  int hw = 0;
  unsigned hu[3] = {0, 2, 3};
  unsigned long long hl = 0;
  double had = 0;
  cudaMalloc(&w, sizeof(int)), cudaMalloc(&u, 3 * sizeof(unsigned)), cudaMalloc(&l, sizeof hl), cudaMalloc(&s, sizeof hs);
  cudaMalloc(&ad, sizeof(double)), cudaMalloc(&af, n * sizeof(float));
  cudaMemcpy(w, &hw, sizeof hw, cudaMemcpyHostToDevice), cudaMemcpy(u, hu, sizeof hu, cudaMemcpyHostToDevice);
  cudaMemcpy(l, &hl, sizeof hl, cudaMemcpyHostToDevice), cudaMemcpy(s, hs, sizeof hs, cudaMemcpyHostToDevice);
  cudaMemcpy(ad, &had, sizeof had, cudaMemcpyHostToDevice);
  k_atomic<<<(n + 63) / 64, 64>>>(w, u, l, s, ad, af, n);
  cudaMemcpy(&hw, w, sizeof hw, cudaMemcpyDeviceToHost), cudaMemcpy(hu, u, sizeof hu, cudaMemcpyDeviceToHost);
  cudaMemcpy(&hl, l, sizeof hl, cudaMemcpyDeviceToHost), cudaMemcpy(hs, s, sizeof hs, cudaMemcpyDeviceToHost);
  cudaMemcpy(&had, ad, sizeof had, cudaMemcpyDeviceToHost), cudaMemcpy(haf, af, sizeof haf, cudaMemcpyDeviceToHost);
  int ew = 0;
  unsigned eu = 0, inc = 2, dec = 3;
  unsigned long long el = 0;
  double ed = 0;
  for (int i = 0; i < n; i++) {
    ew ^= 1 << (i % 31), eu ^= (unsigned)i * 2654435761u, el ^= (unsigned long long)i * 0x9e3779b97f4a7c15ull, ed += 0.5 * i;
    inc = inc >= 6u ? 0 : inc + 1, dec = dec == 0 || dec > 6u ? 6u : dec - 1;
    if (haf[i] != (float)i + 0.5f || hs[2 + i] != -(long long)i) { if (wrong++ < 12) printf("wrong: atomicExch at %d\n", i); }
  }
  if (hw != ew || hu[0] != eu || hl != el) wrong++, printf("wrong: atomicXor\n");
  if (hu[1] != inc || hu[2] != dec) wrong++, printf("wrong: atomicInc %u (%u), atomicDec %u (%u)\n", hu[1], inc, hu[2], dec);
  if (hs[0] != (long long)-50 << 33 || hs[1] != (long long)(n - 51) << 33) wrong++, printf("wrong: atomicMin, atomicMax of 64 bits\n");
  if (had != ed) wrong++, printf("wrong: atomicAdd of doubles: %g, expected %g\n", had, ed);

  printf("library: %d wrong\n", wrong);
  return wrong != 0;
}
