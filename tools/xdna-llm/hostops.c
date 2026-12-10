// Host-side work of plamo3_chain.py (loaded with ctypes, built on first use):
//   attn_rows     attention of consecutive positions for one layer: q/k RMS norm and RoPE, the new k/v into the
//                 bf16 cache, softmax(q K^T * scale) V, bf16 (nearest even) output; (row, KV head) pairs in parallel
//   stage_rows    the multi-row passes' input: optional RMS norm * gain, bf16, the kernel's [k/512][256][rows][2]
//                 layout, and the -136 fold of every row
//   finish_*      their output: (raw - fold) * row scale, then a residual update or SwiGLU (staged for down)
// (KMAX: the widest row; NTMAX rows.)  One call replaces ~30 NumPy calls a layer (~100 us on a busy host).  Built with reassociation allowed (vectorized
// sums: a different fp32 summation order than NumPy's).
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static inline uint16_t bf16(float f) {
  uint32_t u;
  memcpy(&u, &f, 4);
  return (uint16_t)((u + 0x7FFF + ((u >> 16) & 1)) >> 16);
}

#define HD 128  // PLaMo 3's head size (attn_rows checks it)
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

static int nthr = 0;
static int nthreads(void) {
  if (!nthr) {
    const char *e = getenv("HOSTOPS_THREADS");
    nthr = e ? atoi(e) : 1;  // more only on an idle host: oversubscribed, the team stalls at its barrier (4x slower)
    if (nthr < 1) nthr = 1;
  }
  return nthr;
}
void hostops_threads(int n) { nthr = n < 1 ? 1 : n; }

static inline float bf16f(uint16_t b);

// softmax(q K^T * scale) V over n cached positions, bf16 out
// the KV cache of one layer (the NPU's layout): [KV head][block of 16 positions][k [HD/2][16][2], v [16][HD]] bf16
#define KB 16
#define KVB (2 * KB * HD)
static inline uint16_t *kblk(uint16_t *c, int nb, int h, int pos) { return c + ((size_t)h * nb + pos / KB) * KVB; }
#define KAT(b, pos, d) ((b)[((d) >> 1) * 2 * KB + ((pos) % KB) * 2 + ((d) & 1)])  // k[pos][d] in its block b
#define VROW(b, pos) ((b) + KVB / 2 + ((pos) % KB) * HD)

static inline float u2f(uint32_t u) {
  float f;
  memcpy(&f, &u, 4);
  return f;
}

// the g query heads of KV head h (q, out: [g][HD]) over positions lo .. lo+n-1: each k and v converted once for all g
#define GMAX 8
static void attend(const float *q, int g, uint16_t *c, int nb, int h, int lo, int n, float scale, uint16_t *out) {
  float *s = malloc(sizeof(float) * g * n), acc[GMAX][HD], mx[GMAX], sum[GMAX];
  for (int e = 0; e < g; e++) mx[e] = -INFINITY;
  for (int b = lo / KB; b <= (lo + n - 1) / KB; b++) {  // a block's 16 scores at once: k as dim pairs (uint32)
    const uint32_t *K = (const uint32_t *)(c + ((size_t)h * nb + b) * KVB);
    float t[GMAX][KB] = {{0}};
    for (int dp = 0; dp < HD / 2; dp++) {
      float k0[KB], k1[KB];
      for (int j = 0; j < KB; j++) {
        uint32_t u = K[dp * KB + j];
        k0[j] = u2f(u << 16);
        k1[j] = u2f(u & 0xFFFF0000u);
      }
      for (int e = 0; e < g; e++) {
        float q0 = q[e * HD + 2 * dp], q1 = q[e * HD + 2 * dp + 1];
        for (int j = 0; j < KB; j++) t[e][j] += q0 * k0[j] + q1 * k1[j];
      }
    }
    for (int j = 0; j < KB; j++) {
      int p = b * KB + j - lo;
      if (p < 0 || p >= n) continue;
      for (int e = 0; e < g; e++) {
        float v = s[e * n + p] = t[e][j] * scale;
        if (v > mx[e]) mx[e] = v;
      }
    }
  }
  for (int e = 0; e < g; e++) {
    float *se = s + e * n, sm = 0.0f;
    for (int t = 0; t < n; t++) sm += (se[t] = vexpf(se[t] - mx[e]));
    sum[e] = sm;
    for (int i = 0; i < HD; i++) acc[e][i] = 0.0f;
  }
  for (int t = 0; t < n; t++) {
    const uint16_t *V = VROW(kblk(c, nb, h, lo + t), lo + t);
    float v[HD];
    for (int i = 0; i < HD; i++) v[i] = bf16f(V[i]);
    for (int e = 0; e < g; e++) {
      float p = s[e * n + t];
      for (int i = 0; i < HD; i++) acc[e][i] += p * v[i];
    }
  }
  for (int e = 0; e < g; e++) {
    float inv = 1.0f / sum[e];
    for (int i = 0; i < HD; i++) out[e * HD + i] = bf16(acc[e][i] * inv);
  }
  free(s);
}

// rows consecutive positions pos0.. of one layer: qkv [rows][(nh + 2 nkv) hd], cs [rows][2 hd] (this layer's rope
// table per row), window 0 for full attention, cache: nb blocks a KV head (kblk).  Every row's k/v go into the cache
// first; then the (row, KV head) pairs run in parallel (HOSTOPS_THREADS), row j attending to positions lo_j .. pos0 + j.
// Returns -1 (nothing done) for an unsupported shape.
int attn_rows(const float *qkv, int rows, int nh, int nkv, int hd, int pos0, int window, const float *cs,
              const float *qn, const float *kn, uint16_t *cache, int nb, float scale, uint16_t *out) {
  if (hd != HD || nh > 32 || rows > 16 || nh / nkv > GMAX || pos0 + rows > (nb - 1) * KB) return -1;
  int g = nh / nkv, w = (nh + 2 * nkv) * HD;
  static float q[16 * 32 * HD];
  for (int j = 0; j < rows; j++) {
    const float *x = qkv + (size_t)j * w, *c = cs + (size_t)j * 2 * HD;
    for (int h = 0; h < nh; h++) norm_rope(x + h * HD, qn, c, q + ((size_t)j * nh + h) * HD);
    for (int h = 0; h < nkv; h++) {
      int p = pos0 + j;
      uint16_t *b = kblk(cache, nb, h, p), *v = VROW(b, p);
      float t[HD];
      norm_rope(x + (nh + h) * HD, kn, c, t);
      for (int d = 0; d < HD; d++) {
        KAT(b, p, d) = bf16(t[d]);
        v[d] = bf16(x[(nh + nkv + h) * HD + d]);
      }
    }
  }
#pragma omp parallel for collapse(2) schedule(static) num_threads(rows > 1 ? nthreads() : 1)  // one row (a decode step): too little to share
  for (int j = 0; j < rows; j++)
    for (int h = 0; h < nkv; h++) {
      int p = pos0 + j, lo = window > 0 && p - window + 1 > 0 ? p - window + 1 : 0;
      size_t o = ((size_t)j * nh + h * g) * HD;
      attend(q + o, g, cache, nb, h, lo, p + 1 - lo, scale, out + o);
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
#pragma omp parallel for schedule(static) num_threads(n > 1 ? nthreads() : 1)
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
