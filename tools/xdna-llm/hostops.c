// Host-side work of plamo3_chain.py (loaded with ctypes, built on first use):
//   attn_rows     attention of consecutive positions for one layer: q/k RMS norm and RoPE, the new k/v into the
//                 bf16 cache, softmax(q K^T * scale) V, bf16 (nearest even) output; KV heads in parallel
//   stage_rows    the multi-row passes' input: optional RMS norm * gain, bf16, the kernel's [k/512][256][rows][2]
//                 layout, and the -136 fold of every row
//   finish_*      their output: (raw - fold) * row scale, then a residual update or SwiGLU (staged for down)
// (KMAX: the widest row; NTMAX rows.)  One call replaces ~30 NumPy calls a layer (~100 us on a busy host).  Built with reassociation allowed (vectorized
// sums: a different fp32 summation order than NumPy's).
#include <immintrin.h>
#include <math.h>
#include <omp.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static inline uint16_t bf16(float f) {
  uint32_t u;
  memcpy(&u, &f, 4);
  return (uint16_t)((u + 0x7FFF + ((u >> 16) & 1)) >> 16);
}

#ifndef HD
#define HD 128  // the head size (attn_rows checks it); a build a size
#endif
static inline float vexpf(float x);

// y = rope(x * rms(x)^-1 * gain), without the norm if gain is 0; cs: cos [HD] then the signed sin [HD] (-sin for the first half)
static void norm_rope(const float *x, const float *gain, const float *cs, float *y) {
  float t[HD];
  if (gain) {
    float ss = 0.0f;
    for (int d = 0; d < HD; d++) ss += x[d] * x[d];
    float r = 1.0f / sqrtf(ss / HD + 1e-6f);
    for (int d = 0; d < HD; d++) t[d] = x[d] * r * gain[d];
  } else {
    memcpy(t, x, sizeof t);
  }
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
// the KV cache of one layer (the NPU's layout): [KV head][block of 16 positions][k, v][HD/8][16][8 dims] bf16
#define KB 16
#define KVB (2 * KB * HD)
static inline uint16_t *kblk(uint16_t *c, int nb, int h, int pos) { return c + ((size_t)h * nb + pos / KB) * KVB; }
#define KAT(b, pos, d) ((b)[((d) >> 3) * 8 * KB + ((pos) % KB) * 8 + ((d) & 7)])  // k[pos][d] in its block b
#define VAT(b, pos, d) KAT((b) + KVB / 2, pos, d)
// dims 16c .. 16c+15 of a block's k (or v, x = b + KVB / 2) at position pos, in fp32
static inline __m512 row16(const uint16_t *x, int pos, int c) {
  const uint16_t *a = x + (2 * c * KB + pos % KB) * 8;
  __m256i u = _mm256_loadu2_m128i((const __m128i *)(a + KB * 8), (const __m128i *)a);
  return _mm512_castsi512_ps(_mm512_slli_epi32(_mm512_cvtepu16_epi32(u), 16));
}
// [sum a, sum b, sum c, sum d]
static inline __m128 sum4(__m512 a, __m512 b, __m512 c, __m512 d) {
  __m512 x = _mm512_add_ps(_mm512_unpacklo_ps(a, b), _mm512_unpackhi_ps(a, b));
  __m512 y = _mm512_add_ps(_mm512_unpacklo_ps(c, d), _mm512_unpackhi_ps(c, d));
  x = _mm512_add_ps(_mm512_shuffle_ps(x, y, 0x44), _mm512_shuffle_ps(x, y, 0xEE));
  __m256 h = _mm256_add_ps(_mm512_castps512_ps256(x), _mm512_extractf32x8_ps(x, 1));
  return _mm_add_ps(_mm256_castps256_ps128(h), _mm256_extractf128_ps(h, 1));
}
static inline __m512 vexp(__m512 x);
static inline __m256i vbf16(__m512 x);

// the scores of m queries (a constant at each call: the chains stay in registers) at the block's slots a .. b-1 (slot
// i's into s[i], a query every ns)
static inline __attribute__((always_inline)) void dots(const float *const *q, int m, const __m512 (*k)[HD / 16], int a,
                                                       int b, __m512 scale, float *s, int ns) {
  for (int t = a; t < b; t++) {
    __m512 x[12];
#pragma GCC unroll 12
    for (int i = 0; i < m; i++) x[i] = _mm512_mul_ps(k[t][0], _mm512_loadu_ps(q[i]));
#pragma GCC unroll 8
    for (int d = 1; d < HD / 16; d++)
#pragma GCC unroll 12
      for (int i = 0; i < m; i++) x[i] = _mm512_fmadd_ps(k[t][d], _mm512_loadu_ps(q[i] + 16 * d), x[i]);
#pragma GCC unroll 3
    for (int i = 0; i < m; i += 4) {
      __m512 z = _mm512_setzero_ps();
      __m128 r = sum4(x[i], i + 1 < m ? x[i + 1] : z, i + 2 < m ? x[i + 2] : z, i + 3 < m ? x[i + 3] : z);
      r = _mm_mul_ps(r, _mm512_castps512_ps128(scale));
      _mm_store_ss(s + (size_t)i * ns + t, r);
      if (i + 1 < m) _mm_store_ss(s + (size_t)(i + 1) * ns + t, _mm_shuffle_ps(r, r, 1));
      if (i + 2 < m) _mm_store_ss(s + (size_t)(i + 2) * ns + t, _mm_shuffle_ps(r, r, 2));
      if (i + 3 < m) _mm_store_ss(s + (size_t)(i + 3) * ns + t, _mm_shuffle_ps(r, r, 3));
    }
  }
}

// softmax(q K^T * scale) V, bf16 out, of nq queries (q[i], out[i]: [HD]) on KV head h's slots lo .. lo+n-1, all at once,
// a cache block at a time: its k and v are converted once.  Query i sees slot t if t >= from[i] and (t < pos0 or bit
// t - pos0 of vis[i]).
#define QMAX (32 * 8)
static void attend(const float *const *q, int nq, uint16_t *c, int nb, int h, int lo, int n, int pos0, const int *from,
                   const uint32_t *vis, float scale, uint16_t *const *out) {
  int b0 = lo / KB, b1 = (lo + n - 1) / KB, ns = (b1 - b0 + 1) * KB;
  float *s = aligned_alloc(64, sizeof(float) * nq * ns), inv[QMAX];
  __m512 x[KB][HD / 16], sc = _mm512_set1_ps(scale);
  pos0 -= b0 * KB;  // slots from here on: of the blocks b0 .. b1
  lo -= b0 * KB;
  for (int b = 0; b * KB < ns; b++) {
    const uint16_t *K = kblk(c, nb, h, (b0 + b) * KB);
    for (int t = 0; t < KB; t++)
      for (int d = 0; d < HD / 16; d++) x[t][d] = row16(K, t, d);
    int e = 0, t0 = b ? 0 : lo, t1 = lo + n - b * KB < KB ? lo + n - b * KB : KB;
    for (; e + 12 <= nq; e += 12) dots(q + e, 12, x, t0, t1, sc, s + (size_t)e * ns + b * KB, ns);
    for (; e + 6 <= nq; e += 6) dots(q + e, 6, x, t0, t1, sc, s + (size_t)e * ns + b * KB, ns);
    for (; e < nq; e++) dots(q + e, 1, x, t0, t1, sc, s + (size_t)e * ns + b * KB, ns);
  }
  for (int e = 0; e < nq; e++) {
    float *se = s + (size_t)e * ns;
    int a = from[e] - b0 * KB;
    for (int t = 0; t < a || t < lo; t++) se[t] = -INFINITY;
    for (int t = pos0; t < ns; t++)
      if (t >= lo + n || !(vis[e] >> (t - pos0) & 1)) se[t] = -INFINITY;
    __m512 mx = _mm512_set1_ps(-INFINITY), sm = _mm512_setzero_ps();
    for (int t = 0; t < ns; t += 16) mx = _mm512_max_ps(mx, _mm512_load_ps(se + t));
    __m512 top = _mm512_set1_ps(_mm512_reduce_max_ps(mx));
    for (int t = 0; t < ns; t += 16) {
      __m512 x = _mm512_load_ps(se + t);
      __mmask16 ok = _mm512_cmp_ps_mask(x, _mm512_set1_ps(-INFINITY), _CMP_NEQ_OQ);  // 0, not e^-87, where not seen
      x = _mm512_maskz_mov_ps(ok, vexp(_mm512_sub_ps(x, top)));
      _mm512_store_ps(se + t, x);
      sm = _mm512_add_ps(sm, x);
    }
    inv[e] = 1.0f / _mm512_reduce_add_ps(sm);
  }
  static float acc[QMAX][HD] __attribute__((aligned(64)));
#pragma omp threadprivate(acc)
  memset(acc, 0, sizeof(float) * nq * HD);
  for (int b = 0; b * KB < ns; b++) {
    const uint16_t *V = kblk(c, nb, h, (b0 + b) * KB) + KVB / 2;
    for (int t = 0; t < KB; t++)
      for (int d = 0; d < HD / 16; d++) x[t][d] = row16(V, t, d);
    for (int e = 0; e < nq; e++) {
      const float *p = s + (size_t)e * ns + b * KB;
      __m512 a[HD / 16];
#pragma GCC unroll 8
      for (int d = 0; d < HD / 16; d++) a[d] = _mm512_load_ps(acc[e] + 16 * d);
      for (int t = 0; t < KB; t++) {
        __m512 pt = _mm512_set1_ps(p[t]);
#pragma GCC unroll 8
        for (int d = 0; d < HD / 16; d++) a[d] = _mm512_fmadd_ps(pt, x[t][d], a[d]);
      }
#pragma GCC unroll 8
      for (int d = 0; d < HD / 16; d++) _mm512_store_ps(acc[e] + 16 * d, a[d]);
    }
  }
  for (int e = 0; e < nq; e++)
    for (int i = 0; i < HD; i += 16)
      _mm256_storeu_si256((__m256i *)(out[e] + i), vbf16(_mm512_mul_ps(_mm512_load_ps(acc[e] + i), _mm512_set1_ps(inv[e]))));
  free(s);
}

// rows consecutive positions pos0.. of one layer: qkv [rows][(nh + 2 nkv) hd], cs [rows][2 hd] (this layer's rope
// table per row), window 0 for full attention, cache: nb blocks a KV head (kblk).  Every row's k/v go into the cache
// first; then the KV heads run in parallel (HOSTOPS_THREADS), row j attending to positions lo_j .. pos0 + j.  A draft
// tree passes vis (the pass's rows that row j sees, as bits) and depth (row j's position is pos0 + depth[j]; its k and
// v still go to slot pos0 + j: move_kv).
// Returns -1 (nothing done) for an unsupported shape.
int attn_rows(const float *qkv, int rows, int nh, int nkv, int hd, int pos0, int window, const float *cs,
              const float *qn, const float *kn, uint16_t *cache, int nb, float scale, uint16_t *out,
              const uint32_t *vis, const int *depth) {
  if (hd != HD || nh > 32 || rows > 32 || nh / nkv * rows > QMAX || pos0 + rows > (nb - 1) * KB) return -1;
  int g = nh / nkv, w = (nh + 2 * nkv) * HD;
  static float q[32 * 32 * HD];
#pragma omp threadprivate(q)
  float *qs = q;  // the calling thread's
  for (int j = 0; j < rows; j++) {
    const float *x = qkv + (size_t)j * w, *c = cs + (size_t)j * 2 * HD;
    for (int h = 0; h < nh; h++) norm_rope(x + h * HD, qn, c, qs + ((size_t)j * nh + h) * HD);
    for (int h = 0; h < nkv; h++) {
      int p = pos0 + j;
      uint16_t *b = kblk(cache, nb, h, p);
      float t[HD];
      norm_rope(x + (nh + h) * HD, kn, c, t);
      for (int d = 0; d < HD; d++) {
        KAT(b, p, d) = bf16(t[d]);
        VAT(b, p, d) = bf16(x[(nh + nkv + h) * HD + d]);
      }
    }
  }
  int from[QMAX], lo = pos0;
  uint32_t see[QMAX];
  for (int j = 0; j < rows; j++) {
    int p = pos0 + (depth ? depth[j] : j), l = window > 0 && p - window + 1 > 0 ? p - window + 1 : 0;
    if (l < lo) lo = l;
    for (int e = 0; e < g; e++) {
      from[j * g + e] = l;
      see[j * g + e] = vis ? vis[j] : (2u << j) - 1;
    }
  }
#pragma omp parallel for schedule(static) num_threads(rows > 1 ? nthreads() : 1)  // one row (a decode step): too little to share
  for (int h = 0; h < nkv; h++) {
    const float *qp[QMAX];
    uint16_t *op[QMAX];
    for (int j = 0; j < rows; j++)
      for (int e = 0; e < g; e++) {
        size_t o = ((size_t)j * nh + h * g + e) * HD;
        qp[j * g + e] = qs + o;
        op[j * g + e] = out + o;
      }
    attend(qp, rows * g, cache, nb, h, lo, pos0 + rows - lo, pos0, from, see, scale, op);
  }
  return 0;
}

// attn_rows for n texts (bulk translation), the texts in parallel: text i has rows at[i] .. at[i + 1] - 1 of qkv, cs and
// out, positions pos[i].. and a cache of its own
int attn_texts(int n, const int *at, const int *pos, uint16_t *const *cache, const float *qkv, int nh, int nkv, int hd,
               int window, const float *cs, const float *qn, const float *kn, int nb, float scale, uint16_t *out) {
  int rc = 0, th = nthreads();
#pragma omp parallel for schedule(dynamic, 1) num_threads(th) reduction(| : rc)
  for (int i = 0; i < n; i++) {
    size_t a = at[i];
    rc |= attn_rows(qkv + a * (nh + 2 * nkv) * hd, at[i + 1] - at[i], nh, nkv, hd, pos[i], window, cs + a * 2 * hd, qn, kn,
                    cache[i], nb, scale, out + a * nh * hd, 0, 0);
  }
  return rc;
}

// a draft tree's kept rows: slot pos0 + src of one layer's cache moves to slot pos0 + dst, every KV head
void move_kv(uint16_t *cache, int nb, int nkv, int from, int to) {
  for (int h = 0; h < nkv; h++) {
    uint16_t *a = kblk(cache, nb, h, from), *b = kblk(cache, nb, h, to);
    for (int g = 0; g < 2 * (HD / 8); g++) memcpy(b + (g * KB + to % KB) * 8, a + (g * KB + from % KB) * 8, 16);
  }
}

#define KC 512
#define NTMAX 32
#define KMAX 20480

static inline float bf16f(uint16_t b) {
  uint32_t u = (uint32_t)b << 16;
  float f;
  memcpy(&f, &u, 4);
  return f;
}

// The multi-row passes' glue: single passes over the device's output (cold in the cache after the sync), AVX-512 (the
// host is a Strix Halo).  raw is [m/16][nt][16] fp32, a row's 16 floats one cache line; rows >= n are not read.
#define RAW(g, t) (raw + ((size_t)(g) * nt + (t)) * 16)
#define FIN(g, t) _mm512_mul_ps(_mm512_sub_ps(_mm512_loadu_ps(RAW(g, t)), _mm512_set1_ps(fold[t])), \
                                _mm512_loadu_ps(scale + (g) * 16))
#define AHEAD 16  // groups fetched ahead of the loop

static inline __m512 vexp(__m512 x) {  // vexpf's polynomial
  x = _mm512_min_ps(_mm512_max_ps(x, _mm512_set1_ps(-87.0f)), _mm512_set1_ps(88.0f));
  __m512 n = _mm512_roundscale_ps(_mm512_mul_ps(x, _mm512_set1_ps(1.4426950408889634f)), 0);
  __m512 y = _mm512_fnmadd_ps(n, _mm512_set1_ps(0.693145752f), x), p = _mm512_set1_ps(1.0f / 720);
  y = _mm512_fnmadd_ps(n, _mm512_set1_ps(1.42860677e-06f), y);
  const float c[6] = {1.0f, 1.0f, 0.5f, 1.0f / 6, 1.0f / 24, 1.0f / 120};
  for (int k = 5; k >= 0; k--) p = _mm512_fmadd_ps(p, y, _mm512_set1_ps(c[k]));
  return _mm512_scalef_ps(p, n);
}

// 16 fp32 -> bf16, nearest even (bf16() above)
static inline __m256i vbf16(__m512 x) {
  __m512i u = _mm512_castps_si512(x);
  __m512i odd = _mm512_and_si512(_mm512_srli_epi32(u, 16), _mm512_set1_epi32(1));
  u = _mm512_add_epi32(_mm512_add_epi32(u, _mm512_set1_epi32(0x7FFF)), odd);
  return _mm512_cvtepi32_epi16(_mm512_srli_epi32(u, 16));
}
static inline __m512 vbf16f(__m256i b) { return _mm512_castsi512_ps(_mm512_slli_epi32(_mm512_cvtepu16_epi32(b), 16)); }

// 16 k of the rows b[0 .. nt-1] (bf16) -> X: [8 k pairs][nt][2], the kernel's order
static inline void put(const __m256i *b, int nt, uint32_t *X) {
  for (int q = 0; q < nt; q += 8) {
    __m256i a[8], c[8];
    for (int i = 0; i < 8; i += 2) {
      a[i] = _mm256_unpacklo_epi32(b[q + i], b[q + i + 1]);
      a[i + 1] = _mm256_unpackhi_epi32(b[q + i], b[q + i + 1]);
    }
    for (int i = 0; i < 8; i += 4)
      for (int j = 0; j < 2; j++) {
        c[i + 2 * j] = _mm256_unpacklo_epi64(a[i + j], a[i + 2 + j]);
        c[i + 2 * j + 1] = _mm256_unpackhi_epi64(a[i + j], a[i + 2 + j]);
      }
    for (int i = 0; i < 4; i++) {
      _mm256_storeu_si256((__m256i *)(X + i * nt + q), _mm256_permute2x128_si256(c[i], c[i + 4], 0x20));
      _mm256_storeu_si256((__m256i *)(X + (i + 4) * nt + q), _mm256_permute2x128_si256(c[i], c[i + 4], 0x31));
    }
  }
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

// x [nt][k] (rows >= n: zero; nt a multiple of 8) -> X [k/512][256][nt][2] bf16 and fold[t] = 136 * the sum of row t;
// gain: RMS norm * gain first
void stage_rows(const float *x, int n, int nt, int k, const float *gain, uint16_t *X, float *fold) {
  __m512 r[NTMAX], f[NTMAX];
  __m256i b[NTMAX];
  for (int t = 0; t < nt; t++) {
    f[t] = _mm512_setzero_ps();
    b[t] = _mm256_setzero_si256();
    if (t < n) r[t] = _mm512_set1_ps(gain ? rms_inv(x + (size_t)t * k, k) : 1.0f);
  }
  for (int i = 0; i < k; i += 16) {
    __m512 g = gain ? _mm512_loadu_ps(gain + i) : _mm512_set1_ps(1.0f);
    for (int t = 0; t < n; t++) {
      b[t] = vbf16(_mm512_mul_ps(_mm512_mul_ps(_mm512_loadu_ps(x + (size_t)t * k + i), r[t]), g));
      f[t] = _mm512_add_ps(f[t], vbf16f(b[t]));
    }
    put(b, nt, (uint32_t *)X + (size_t)i / 2 * nt);
  }
  for (int t = 0; t < nt; t++) fold[t] = 136.0f * _mm512_reduce_add_ps(f[t]);
}

// the same for bf16 bits xb [nt][k]
void stage_bf16(const uint16_t *xb, int n, int nt, int k, uint16_t *X, float *fold) {
  __m512 f[NTMAX];
  __m256i b[NTMAX];
  for (int t = 0; t < nt; t++) {
    f[t] = _mm512_setzero_ps();
    b[t] = _mm256_setzero_si256();
  }
  for (int i = 0; i < k; i += 16) {
    for (int t = 0; t < n; t++) {
      b[t] = _mm256_loadu_si256((const __m256i *)(xb + (size_t)t * k + i));
      f[t] = _mm512_add_ps(f[t], vbf16f(b[t]));
    }
    put(b, nt, (uint32_t *)X + (size_t)i / 2 * nt);
  }
  for (int t = 0; t < nt; t++) fold[t] = 136.0f * _mm512_reduce_add_ps(f[t]);
}

// bf16 xb [n][k] -> the fused chain's input order (rows_design.py): X [k/8][nt rows][8 k], rows >= n zero
void stage_blk(const uint16_t *xb, int n, int nt, int k, uint16_t *X) {
  for (int i = 0; i < k; i += 8)
    for (int t = 0; t < nt; t++)
      _mm_storeu_si128((__m128i *)(X + (size_t)i * nt + t * 8),
                       t < n ? _mm_loadu_si128((const __m128i *)(xb + (size_t)t * k + i)) : _mm_setzero_si128());
}

// raw [m/16][nt][16] -> y [n][ys] (columns 0..m) = (raw - fold[t]) * scale[row]
void finish_rows(const float *raw, int m, int nt, int n, const float *fold, const float *scale, float *y, int ys) {
  for (int g = 0; g < m / 16; g++)
    for (int t = 0; t < n; t++) {
      _mm_prefetch((const char *)RAW(g + AHEAD, t), _MM_HINT_T0);
      _mm512_storeu_ps(y + (size_t)t * ys + g * 16, FIN(g, t));
    }
}

// h[t] += rms(o[t]) * gain for rows t < n (o = the finished output)
void finish_res(const float *raw, int m, int nt, int n, const float *fold, const float *scale, const float *gain,
                float *h) {
  static float o[NTMAX * KMAX];
  finish_rows(raw, m, nt, n, fold, scale, o, m);
  for (int t = 0; t < n; t++) {
    const float *ot = o + (size_t)t * m;
    float rr = rms_inv(ot, m);
    for (int i = 0; i < m; i++) h[(size_t)t * m + i] += ot[i] * rr * gain[i];
  }
}

// gate_up (m = 2 * inter rows: gate then up) -> silu(gate) * up, staged for the down projection
void finish_swiglu(const float *raw, int m, int nt, int n, const float *fold, const float *scale, uint16_t *X,
                   float *fold_out) {
  int G = m / 32;  // 16-row groups of the gate half; the up half follows
  __m512 f[NTMAX];
  __m256i b[NTMAX];
  for (int t = 0; t < nt; t++) {
    f[t] = _mm512_setzero_ps();
    b[t] = _mm256_setzero_si256();
  }
  for (int g = 0; g < G; g++) {
    for (int t = 0; t < n; t++) {
      _mm_prefetch((const char *)RAW(g + AHEAD, t), _MM_HINT_T0);
      _mm_prefetch((const char *)RAW(G + g + AHEAD, t), _MM_HINT_T0);
      __m512 a = FIN(g, t), u = FIN(G + g, t), one = _mm512_set1_ps(1.0f);
      __m512 e = vexp(_mm512_sub_ps(_mm512_setzero_ps(), a));
      b[t] = vbf16(_mm512_mul_ps(_mm512_div_ps(a, _mm512_add_ps(one, e)), u));
      f[t] = _mm512_add_ps(f[t], vbf16f(b[t]));
    }
    put(b, nt, (uint32_t *)X + (size_t)g * 8 * nt);
  }
  for (int t = 0; t < nt; t++) fold_out[t] = 136.0f * _mm512_reduce_add_ps(f[t]);
}

// ---- draft heads on the host: int4 matrices (codes + 8; 64 bytes hold elements 0..63 in the low nibbles, 64..127 in
// the high ones) times int8 vectors, AVX-512 VNNI
#define DHID 2560
typedef struct {
  int8_t v[DHID] __attribute__((aligned(64)));
  float scale;
  int32_t sum8;
} dvec;

static void quant8(const float *x, dvec *q) {
  float m = 1e-9f;
  for (int i = 0; i < DHID; i++) m = fabsf(x[i]) > m ? fabsf(x[i]) : m;
  q->scale = m / 127.0f;
  int32_t s = 0;
  __m512 r = _mm512_set1_ps(127.0f / m);
  for (int i = 0; i < DHID; i += 16) {
    __m512i v = _mm512_cvtps_epi32(_mm512_mul_ps(_mm512_loadu_ps(x + i), r));
    _mm_store_si128((__m128i *)(q->v + i), _mm512_cvtepi32_epi8(v));
    s += _mm512_reduce_add_epi32(v);
  }
  q->sum8 = 8 * s;
}

// y[j][r - lo] = row r of w (its scale: s[r]) . x[j], for j < nx (<= 2), rows lo .. hi-1
static void mv4(const uint8_t *w, const float *s, int lo, int hi, const dvec *x, int nx, float *const *y) {
  const __m512i f = _mm512_set1_epi8(15);
  for (int r = lo; r < hi; r++) {
    const uint8_t *b = w + (size_t)r * (DHID / 2);
    __m512i a[2][2] = {{_mm512_setzero_si512(), _mm512_setzero_si512()}, {_mm512_setzero_si512(), _mm512_setzero_si512()}};
    for (int i = 0; i < DHID / 128; i++) {
      __m512i c = _mm512_loadu_si512(b + i * 64), l = _mm512_and_si512(c, f);
      __m512i h = _mm512_and_si512(_mm512_srli_epi16(c, 4), f);
      for (int j = 0; j < nx; j++) {
        a[j][0] = _mm512_dpbusd_epi32(a[j][0], l, _mm512_load_si512(x[j].v + i * 128));
        a[j][1] = _mm512_dpbusd_epi32(a[j][1], h, _mm512_load_si512(x[j].v + i * 128 + 64));
      }
    }
    for (int j = 0; j < nx; j++)
      y[j][r - lo] = (float)(_mm512_reduce_add_epi32(_mm512_add_epi32(a[j][0], a[j][1])) - x[j].sum8) * x[j].scale * s[r];
  }
}

// Two draft heads (y = y + silu(W y + b) a block, nb blocks; w[block]: both heads' rows, [2 H][H]) after the hidden
// state hn (normed), then the LM head's nv rows lm.  For each head its `top` best rows (id: lm's row numbers) and
// their probabilities at a temperature.
void draft(const float *hn, int nb, const uint8_t *const *w, const float *const *ws, const float *const *bias,
           const uint8_t *lm, const float *lms, int nv, float temp, int top, int32_t *id, float *prob) {
  static dvec x[2];
  static float y[2][DHID] __attribute__((aligned(64))), t[2 * DHID] __attribute__((aligned(64)));
  float *lg = aligned_alloc(64, sizeof(float) * 2 * ((nv + 15) & ~15));
  int nl = (nv + 15) & ~15, step = 256;
  for (int k = 0; k < 2; k++) memcpy(y[k], hn, sizeof y[k]);
#pragma omp parallel num_threads(omp_get_num_procs() < 16 ? nthreads() : 8)  // ~60 MB of weights: 2.5 ms on 2, 1.0 on 8
  {
    for (int j = 0; j < nb; j++) {
#pragma omp single
      for (int k = 0; k < 2; k++) quant8(y[k], &x[k]);
#pragma omp for schedule(static)
      for (int c = 0; c < 2 * DHID / 128; c++) {
        float *o = t + c * 128;
        mv4(w[j], ws[j], c * 128, (c + 1) * 128, &x[c / (DHID / 128)], 1, &o);
        for (int i = 0; i < 128; i += 16) {
          __m512 v = _mm512_add_ps(_mm512_load_ps(o + i), _mm512_loadu_ps(bias[j] + c * 128 + i));
          __m512 e = vexp(_mm512_sub_ps(_mm512_setzero_ps(), v));
          float *d = (float *)y + c * 128 + i;
          _mm512_store_ps(d, _mm512_add_ps(_mm512_load_ps(d), _mm512_div_ps(v, _mm512_add_ps(_mm512_set1_ps(1.0f), e))));
        }
      }
    }
#pragma omp single
    for (int k = 0; k < 2; k++) quant8(y[k], &x[k]);
#pragma omp for schedule(static)
    for (int c = 0; c < (nv + step - 1) / step; c++) {
      float *o[2] = {lg + c * step, lg + nl + c * step};
      mv4(lm, lms, c * step, (c + 1) * step < nv ? (c + 1) * step : nv, x, 2, o);
    }
#pragma omp for schedule(static)
    for (int k = 0; k < 2; k++) {
      const float *l = lg + k * nl;
      int n = 0;
      float v[16];
      for (int i = nv; i < nl; i++) lg[k * nl + i] = -INFINITY;
      for (int i = 0; i < nl; i += 16) {
        __m512 z = _mm512_load_ps(l + i);
        __mmask16 m = n < top ? 0xFFFF : _mm512_cmp_ps_mask(z, _mm512_set1_ps(v[top - 1]), _CMP_GT_OQ);
        for (; m; m &= m - 1) {  // insert into the sorted best
          int q = i + __builtin_ctz(m), p;
          if (q >= nv || (n == top && l[q] <= v[top - 1])) continue;
          for (p = n < top ? n++ : top - 1; p > 0 && v[p - 1] < l[q]; p--) {
            v[p] = v[p - 1];
            id[k * top + p] = id[k * top + p - 1];
          }
          v[p] = l[q];
          id[k * top + p] = q;
        }
      }
      __m512 s = _mm512_setzero_ps(), it = _mm512_set1_ps(1.0f / temp), mx = _mm512_set1_ps(v[0]);
      for (int i = 0; i < nl; i += 16) {
        __m512 z = _mm512_load_ps(l + i);
        __mmask16 ok = _mm512_cmp_ps_mask(z, _mm512_set1_ps(-INFINITY), _CMP_NEQ_OQ);
        s = _mm512_add_ps(s, _mm512_maskz_mov_ps(ok, vexp(_mm512_mul_ps(_mm512_sub_ps(z, mx), it))));
      }
      float inv = 1.0f / _mm512_reduce_add_ps(s);
      for (int i = 0; i < top; i++) prob[k * top + i] = expf((v[i] - v[0]) / temp) * inv;
    }
  }
  free(lg);
}
