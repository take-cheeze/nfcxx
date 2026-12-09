// Host-side work of plamo3_chain.py (loaded with ctypes, built on first use):
//   attn_step     one position's attention for one layer: q/k RMS norm and RoPE, the new k/v into the fp32 cache,
//                 softmax(q K^T * scale) V over positions lo..pos, bf16 (nearest even) output
//   stage_rows    the multi-row passes' input: optional RMS norm * gain, bf16, the kernel's [k/512][256][rows][2]
//                 layout, and the -136 fold of every row
//   finish_*      their output: (raw - fold) * row scale, then a residual update or SwiGLU (staged for down)
// (KMAX: the widest row; NTMAX rows.)  One call replaces ~30 NumPy calls a layer (~100 us on a busy host).  Built with reassociation allowed (vectorized
// sums: a different fp32 summation order than NumPy's).
#include <math.h>
#include <stdint.h>
#include <string.h>

static inline uint16_t bf16(float f) {
  uint32_t u;
  memcpy(&u, &f, 4);
  return (uint16_t)((u + 0x7FFF + ((u >> 16) & 1)) >> 16);
}

#define HD 128  // PLaMo 3's head size (attn_step checks it)
static inline float vexpf(float x);

// y = rope(x * rms(x)^-1 * gain); cs: cos [HD] then the signed sin [HD] (-sin for the first half)
static void norm_rope(const float *x, const float *gain, const float *cs, float *y) {
  float ss = 0.0f;
  for (int d = 0; d < HD; d++) ss += x[d] * x[d];
  float r = 1.0f / sqrtf(ss / HD + 1e-6f);
  float t[HD];
  for (int d = 0; d < HD; d++) t[d] = x[d] * r * gain[d];
  for (int d = 0; d < HD / 2; d++) y[d] = t[d] * cs[d] + t[d + HD / 2] * cs[HD + d];
  for (int d = HD / 2; d < HD; d++) y[d] = t[d] * cs[d] + t[d - HD / 2] * cs[HD + d];
}

// returns -1 (nothing done) for an unsupported shape
int attn_step(const float *qkv, int nh, int nkv, int hd, int pos, int lo, const float *cs, const float *qn,
              const float *kn, float *kc, float *vc, int maxlen, float scale, uint16_t *out) {
  if (hd != HD || nh > 32 || pos + 1 - lo > 8192) return -1;
  int g = nh / nkv, n = pos + 1 - lo;
  float q[32 * HD], s[8192], acc[HD];
  for (int h = 0; h < nh; h++) norm_rope(qkv + h * hd, qn, cs, q + h * hd);
  for (int h = 0; h < nkv; h++) {
    norm_rope(qkv + (nh + h) * hd, kn, cs, kc + ((size_t)h * maxlen + pos) * hd);
    memcpy(vc + ((size_t)h * maxlen + pos) * hd, qkv + (nh + nkv + h) * hd, hd * sizeof(float));
  }
  for (int h = 0; h < nh; h++) {
    const float *qh = q + h * hd;
    const float *K = kc + ((size_t)(h / g) * maxlen + lo) * hd, *V = vc + ((size_t)(h / g) * maxlen + lo) * hd;
    float mx = -INFINITY;
    for (int t = 0; t < n; t++) {
      float d = 0.0f;
      for (int i = 0; i < HD; i++) d += qh[i] * K[(size_t)t * HD + i];
      s[t] = d * scale;
      if (s[t] > mx) mx = s[t];
    }
    float sum = 0.0f;
    for (int t = 0; t < n; t++) sum += (s[t] = vexpf(s[t] - mx));
    for (int i = 0; i < HD; i++) acc[i] = 0.0f;
    for (int t = 0; t < n; t++)
      for (int i = 0; i < HD; i++) acc[i] += s[t] * V[(size_t)t * HD + i];
    float inv = 1.0f / sum;
    for (int i = 0; i < HD; i++) out[h * HD + i] = bf16(acc[i] * inv);
  }
  return 0;
}

#define KC 512
#define NTMAX 16
#define KMAX 20480
static float ftmp[NTMAX * KMAX];
static uint16_t btmp[NTMAX * KMAX];

static inline float bf16f(uint16_t b) {
  uint32_t u = (uint32_t)b << 16;
  float f;
  memcpy(&f, &u, 4);
  return f;
}

static inline float rms_inv(const float *x, int k) {
  float ss = 0.0f;
  for (int i = 0; i < k; i++) ss += x[i] * x[i];
  return 1.0f / sqrtf(ss / k + 1e-6f);
}

// e^x, x clamped to [-87, 88] (vectorizable: no libm calls): ln 2 split for the range reduction, Taylor degree 6 on
// |y| <= ln2/2; max relative error 2.3e-7 (NumPy's float32 exp: 2.0e-7)
static inline float vexpf(float x) {
  x = x < -87.0f ? -87.0f : x > 88.0f ? 88.0f : x;
  int32_t n = (int32_t)(x * 1.4426950408889634f + 128.5f) - 128;  // round to nearest (the sum is > 0)
  float y = (x - (float)n * 0.693145752f) - (float)n * 1.42860677e-06f;
  float p = 1.0f + y * (1.0f + y * (0.5f + y * (1.0f / 6 + y * (1.0f / 24 + y * (1.0f / 120 + y * (1.0f / 720))))));
  union {
    uint32_t u;
    float f;
  } e = {.u = (uint32_t)(n + 127) << 23};
  return p * e.f;
}

// rows of bf16 bits b [nt][k] -> X in the kernel's [k/512][256][nt][2] order, fold[t] = 136 * sum of row t
static void pack(const uint16_t *b, int nt, int k, uint16_t *X, float *fold) {
  for (int t = 0; t < nt; t++) {
    double f = 0.0;
    for (int i = 0; i < k; i++) f += bf16f(b[(size_t)t * k + i]);
    fold[t] = (float)(136.0 * f);
  }
  const uint32_t *b2 = (const uint32_t *)b;  // pairs of k
  uint32_t *X2 = (uint32_t *)X;
  size_t o = 0;
  for (int p = 0; p < k / 2; p++)
    for (int t = 0; t < nt; t++) X2[o++] = b2[(size_t)t * (k / 2) + p];
}

// x [nt][k] (rows >= n: zero) -> X and folds; gain: RMS norm * gain first
void stage_rows(const float *x, int n, int nt, int k, const float *gain, uint16_t *X, float *fold) {
  for (int t = 0; t < nt; t++) {
    const float *xr = x + (size_t)t * k;
    uint16_t *br = btmp + (size_t)t * k;
    if (t >= n) {
      memset(br, 0, k * sizeof(uint16_t));
      continue;
    }
    float r = gain ? rms_inv(xr, k) : 1.0f;
    for (int i = 0; i < k; i++) br[i] = bf16(gain ? xr[i] * r * gain[i] : xr[i]);
  }
  pack(btmp, nt, k, X, fold);
}

// the same for bf16 bits xb [nt][k]
void stage_bf16(const uint16_t *xb, int n, int nt, int k, uint16_t *X, float *fold) {
  memcpy(btmp, xb, (size_t)n * k * sizeof(uint16_t));
  memset(btmp + (size_t)n * k, 0, (size_t)(nt - n) * k * sizeof(uint16_t));
  pack(btmp, nt, k, X, fold);
}

// raw [m/16][nt][16] -> y [nt][ys] (columns 0..m) = (raw - fold[t]) * scale[row]
void finish_rows(const float *raw, int m, int nt, const float *fold, const float *scale, float *y, int ys) {
  for (int g = 0; g < m / 16; g++)
    for (int t = 0; t < nt; t++)
      for (int r = 0; r < 16; r++) y[(size_t)t * ys + g * 16 + r] = (raw[((size_t)g * nt + t) * 16 + r] - fold[t]) * scale[g * 16 + r];
}

// h[t] += rms(o[t]) * gain for rows t < n (o = the finished output)
void finish_res(const float *raw, int m, int nt, int n, const float *fold, const float *scale, const float *gain,
                float *h) {
  finish_rows(raw, m, nt, fold, scale, ftmp, m);
  for (int t = 0; t < n; t++) {
    const float *o = ftmp + (size_t)t * m;
    float rr = rms_inv(o, m);
    for (int i = 0; i < m; i++) h[(size_t)t * m + i] += o[i] * rr * gain[i];
  }
}

// gate_up (m = 2 * inter rows: gate then up) -> silu(gate) * up, staged for the down projection
void finish_swiglu(const float *raw, int m, int nt, int n, const float *fold, const float *scale, uint16_t *X,
                   float *fold_out) {
  int inter = m / 2;
  finish_rows(raw, m, nt, fold, scale, ftmp, m);
  for (int t = 0; t < nt; t++) {
    float *__restrict gu = ftmp + (size_t)t * m;
    uint16_t *__restrict br = btmp + (size_t)t * inter;
    if (t >= n) {
      memset(br, 0, inter * sizeof(uint16_t));
      continue;
    }
    for (int i = 0; i < inter; i++) gu[i] = gu[i] / (1.0f + vexpf(-gu[i])) * gu[inter + i];
    for (int i = 0; i < inter; i++) br[i] = bf16(gu[i]);
  }
  pack(btmp, nt, inter, X, fold_out);
}
