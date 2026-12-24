// The host half of a fused layer (plamo3_hybrid.py Hybrid.step) natively: the card's qkv (fp16 dot products) -> q/k
// norms, RoPE, the KV cache (fp16), attention, and the int8 hi/lo rows of o's input, straight into the card's buffer.
// Also the LM head's candidate rescoring. AVX2 + FMA + F16C; built on first use by host_kernels.py.
//
// One pool of worker threads serves every caller: the serving threads (one a group of sequences) take turns waiting
// for the card, so whichever is on the host gets all the workers. A caller works on its own job too.
#include <immintrin.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace {

struct Job {
  std::function<void(int)> f;
  int n;
  std::atomic<int> next{0}, done{0};
  std::mutex m;
  std::condition_variable cv;
  void work() {
    int k = 0;
    for (int i; (i = next.fetch_add(1)) < n; ++k) f(i);
    if (k && done.fetch_add(k) + k == n) {
      std::lock_guard<std::mutex> l(m);
      cv.notify_all();
    }
  }
};

struct Pool {
  std::mutex m;
  std::condition_variable cv;
  std::deque<std::shared_ptr<Job>> jobs;
  int workers = 0;
  void loop() {
    for (;;) {
      std::shared_ptr<Job> j;
      {
        std::unique_lock<std::mutex> l(m);
        cv.wait(l, [&] { return !jobs.empty(); });
        j = jobs.front();
        if (j->next.load() >= j->n) {
          jobs.pop_front();
          continue;
        }
      }
      j->work();
    }
  }
  void run(int n, std::function<void(int)> f) {
    auto j = std::make_shared<Job>();
    j->f = std::move(f);
    j->n = n;
    if (n > 1 && workers) {
      {
        std::lock_guard<std::mutex> l(m);
        jobs.push_back(j);
      }
      cv.notify_all();
    }
    j->work();
    std::unique_lock<std::mutex> l(j->m);
    j->cv.wait(l, [&] { return j->done.load() == j->n; });
  }
};

Pool &pool() {
  static Pool *p = new Pool;  // never destroyed: its threads are detached
  return *p;
}

constexpr float EPS = 1e-6f;

inline float hsum(__m256 v) {
  __m128 s = _mm_add_ps(_mm256_castps256_ps128(v), _mm256_extractf128_ps(v, 1));
  s = _mm_add_ps(s, _mm_movehl_ps(s, s));
  return _mm_cvtss_f32(_mm_add_ss(s, _mm_movehdup_ps(s)));
}

inline __m256 loadh(const uint16_t *p) { return _mm256_cvtph_ps(_mm_loadu_si128((const __m128i *)p)); }

inline __m256 vexp(__m256 x) {  // x <= 0 (scores less their maximum); below -87: 0
  __m256 under = _mm256_cmp_ps(x, _mm256_set1_ps(-87.0f), _CMP_LT_OQ);
  __m256 n = _mm256_round_ps(_mm256_mul_ps(x, _mm256_set1_ps(1.44269504f)), _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC);
  __m256 r = _mm256_fnmadd_ps(n, _mm256_set1_ps(0.693359375f), x);
  r = _mm256_fnmadd_ps(n, _mm256_set1_ps(-2.12194440e-4f), r);
  __m256 p = _mm256_set1_ps(1.9875691500e-4f);
  for (float c : {1.3981999507e-3f, 8.3334519073e-3f, 4.1665795894e-2f, 1.6666665459e-1f, 5.0000001201e-1f, 1.0f, 1.0f})
    p = _mm256_fmadd_ps(p, r, _mm256_set1_ps(c));
  __m256i e = _mm256_slli_epi32(_mm256_add_epi32(_mm256_cvtps_epi32(n), _mm256_set1_epi32(127)), 23);
  return _mm256_andnot_ps(under, _mm256_mul_ps(p, _mm256_castsi256_ps(e)));
}

// x [hd] -> the RMS-normalized x times g, rotated by cos / sin [hd] (their halves are equal)
void norm_rope(float *x, const float *g, const float *cs, const float *sn, int hd) {
  __m256 s = _mm256_setzero_ps();
  for (int i = 0; i < hd; i += 8) s = _mm256_fmadd_ps(_mm256_loadu_ps(x + i), _mm256_loadu_ps(x + i), s);
  __m256 k = _mm256_set1_ps(1.0f / std::sqrt(hsum(s) / hd + EPS));
  int h = hd / 2;
  for (int i = 0; i < h; i += 8) {
    __m256 a = _mm256_mul_ps(_mm256_mul_ps(_mm256_loadu_ps(x + i), k), _mm256_loadu_ps(g + i));
    __m256 b = _mm256_mul_ps(_mm256_mul_ps(_mm256_loadu_ps(x + h + i), k), _mm256_loadu_ps(g + h + i));
    __m256 c = _mm256_loadu_ps(cs + i), d = _mm256_loadu_ps(sn + i);
    _mm256_storeu_ps(x + i, _mm256_fmsub_ps(a, c, _mm256_mul_ps(b, d)));
    _mm256_storeu_ps(x + h + i, _mm256_fmadd_ps(b, c, _mm256_mul_ps(a, d)));
  }
}

}  // namespace

extern "C" {

// Worker threads besides the callers (only grows).
void hk_threads(int n) {
  Pool &p = pool();
  std::lock_guard<std::mutex> l(p.m);
  for (; p.workers < n; ++p.workers) std::thread([&p] { p.loop(); }).detach();
}

struct AttArgs {
  const uint16_t *qkv;  // [cores, rows, nq / cores] fp16, the card's output (rows: the compiled row count)
  const float *scale;   // [nq] column scales
  const float *nq, *nk;  // [hd] the q and k norms' gains
  const float *cos, *sin;  // [ctx, hd]
  uint16_t *K, *V;      // [slots, nkv, ctx, hd] fp16
  const int32_t *slot, *pos;  // [n] each row's KV slot and position
  int8_t *out;          // [2 rows, nh hd]: rows 2 r (hi) and 2 r + 1 (lo); the rest is zeroed
  int32_t n, rows, cores, nh, nkv, hd, ctx;
  float lo;             // the low part's factor
};

// One layer's host work for n rows. A row attends to positions 0 .. its own of its slot, so a prompt chunk's rows
// need the whole chunk's keys first: all keys and values are stored before any attention.
void hk_attention(const AttArgs *pa) {
  const AttArgs a = *pa;
  const int nh = a.nh, nkv = a.nkv, hd = a.hd, g = nh / nkv, qd = nh * hd, kd = nkv * hd, N = qd + 2 * kd;
  const int per = N / a.cores;
  static thread_local std::vector<float> qbuf;
  qbuf.resize((size_t)a.n * qd);
  float *Q = qbuf.data();
  constexpr int CH = 4;
  const int chunks = (a.n + CH - 1) / CH;
  pool().run(chunks, [&](int c) {
    std::vector<float> x(N);
    for (int r = c * CH; r < std::min(a.n, (c + 1) * CH); ++r) {
      for (int k = 0; k < a.cores; ++k) {
        const uint16_t *s = a.qkv + ((size_t)k * a.rows + r) * per;
        for (int i = 0; i < per; i += 8)
          _mm256_storeu_ps(&x[k * per + i], _mm256_mul_ps(loadh(s + i), _mm256_loadu_ps(a.scale + k * per + i)));
      }
      const float *cs = a.cos + (size_t)a.pos[r] * hd, *sn = a.sin + (size_t)a.pos[r] * hd;
      for (int h = 0; h < nh; ++h) norm_rope(&x[h * hd], a.nq, cs, sn, hd);
      memcpy(Q + (size_t)r * qd, x.data(), qd * sizeof(float));
      for (int h = 0; h < nkv; ++h) {
        norm_rope(&x[qd + h * hd], a.nk, cs, sn, hd);
        size_t at = (((size_t)a.slot[r] * nkv + h) * a.ctx + a.pos[r]) * hd;
        for (int i = 0; i < hd; i += 8) {
          _mm_storeu_si128((__m128i *)(a.K + at + i), _mm256_cvtps_ph(_mm256_loadu_ps(&x[qd + h * hd + i]), 0));
          _mm_storeu_si128((__m128i *)(a.V + at + i), _mm256_cvtps_ph(_mm256_loadu_ps(&x[qd + kd + h * hd + i]), 0));
        }
      }
    }
  });
  const float inv = 1.0f / std::sqrt((float)hd);
  pool().run(chunks, [&](int c) {
    std::vector<float> p, y(qd);
    for (int r = c * CH; r < std::min(a.n, (c + 1) * CH); ++r) {
      const int S = a.pos[r] + 1, Sp = (S + 7) & ~7;
      p.resize((size_t)g * Sp);
      for (int h = 0; h < nkv; ++h) {
        size_t at = ((size_t)a.slot[r] * nkv + h) * a.ctx * hd;
        const uint16_t *K = a.K + at, *V = a.V + at;
        const float *q = Q + (size_t)r * qd + (size_t)h * g * hd;
        for (int s = 0; s < S; ++s) {  // the head's g queries against one key: the key is converted once
          __m256 acc[16];
          for (int j = 0; j < g; ++j) acc[j] = _mm256_setzero_ps();
          for (int i = 0; i < hd; i += 8) {
            __m256 k = loadh(K + (size_t)s * hd + i);
            for (int j = 0; j < g; ++j) acc[j] = _mm256_fmadd_ps(k, _mm256_loadu_ps(q + j * hd + i), acc[j]);
          }
          for (int j = 0; j < g; ++j) p[j * Sp + s] = hsum(acc[j]) * inv;
        }
        for (int j = 0; j < g; ++j) {  // softmax
          float *w = &p[j * Sp], m = w[0];
          for (int s = 1; s < S; ++s) m = std::max(m, w[s]);
          for (int s = S; s < Sp; ++s) w[s] = -INFINITY;
          __m256 t = _mm256_setzero_ps(), mm = _mm256_set1_ps(m);
          for (int s = 0; s < Sp; s += 8) {
            __m256 e = vexp(_mm256_sub_ps(_mm256_loadu_ps(w + s), mm));
            _mm256_storeu_ps(w + s, e);
            t = _mm256_add_ps(t, e);
          }
          __m256 k = _mm256_set1_ps(1.0f / hsum(t));
          for (int s = 0; s < Sp; s += 8) _mm256_storeu_ps(w + s, _mm256_mul_ps(_mm256_loadu_ps(w + s), k));
        }
        float *o = &y[h * g * hd];
        for (int i = 0; i < hd; i += 8) {  // a column block of V at a time, all g heads
          __m256 acc[16];
          for (int j = 0; j < g; ++j) acc[j] = _mm256_setzero_ps();
          for (int s = 0; s < S; ++s) {
            __m256 v = loadh(V + (size_t)s * hd + i);
            for (int j = 0; j < g; ++j) acc[j] = _mm256_fmadd_ps(v, _mm256_broadcast_ss(&p[j * Sp + s]), acc[j]);
          }
          for (int j = 0; j < g; ++j) _mm256_storeu_ps(o + j * hd + i, acc[j]);
        }
      }
      // int8 hi and lo parts at the row's scale
      const __m256 sign = _mm256_set1_ps(-0.0f);
      __m256 mx = _mm256_set1_ps(1e-8f);
      for (int i = 0; i < qd; i += 8) mx = _mm256_max_ps(mx, _mm256_andnot_ps(sign, _mm256_loadu_ps(&y[i])));
      float mv[8], m = 0;
      _mm256_storeu_ps(mv, mx);
      for (float v : mv) m = std::max(m, v);
      const __m256 k = _mm256_set1_ps(127.0f / m), lo = _mm256_set1_ps(a.lo);
      const __m256i order = _mm256_setr_epi32(0, 4, 1, 5, 2, 6, 3, 7);
      constexpr int RN = _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC;
      int8_t *oh = a.out + (size_t)2 * r * qd, *ol = oh + qd;
      for (int i = 0; i < qd; i += 32) {
        __m256i vh[4], vl[4];
        for (int j = 0; j < 4; ++j) {
          __m256 v = _mm256_mul_ps(_mm256_loadu_ps(&y[i + 8 * j]), k), h = _mm256_round_ps(v, RN);
          vh[j] = _mm256_cvtps_epi32(h);
          vl[j] = _mm256_cvtps_epi32(_mm256_mul_ps(_mm256_sub_ps(v, h), lo));
        }
        auto pack = [&](__m256i *v, int8_t *d) {
          __m256i b = _mm256_packs_epi16(_mm256_packs_epi32(v[0], v[1]), _mm256_packs_epi32(v[2], v[3]));
          _mm256_storeu_si256((__m256i *)d, _mm256_permutevar8x32_epi32(b, order));
        };
        pack(vh, oh + i);
        pack(vl, ol + i);
      }
    }
  });
  memset(a.out + (size_t)2 * a.n * qd, 0, (size_t)2 * (a.rows - a.n) * qd);
}

// The best of each row's candidate columns: W [V, K] int8 (a column's weights contiguous), s [V] its column scales,
// x [n, K]; row r's candidates are cols[at[r] .. at[r + 1]). ids[r]: the column of the largest logit (the first).
void hk_rescore(const int8_t *W, const float *s, const float *x, int n, int K, const int64_t *cols, const int64_t *at,
                int64_t *ids) {
  pool().run(n, [&](int r) {
    float best = -INFINITY;
    for (int64_t c = at[r]; c < at[r + 1]; ++c) {
      const int8_t *w = W + cols[c] * K;
      __m256 t[4] = {_mm256_setzero_ps(), _mm256_setzero_ps(), _mm256_setzero_ps(), _mm256_setzero_ps()};
      for (int i = 0; i < K; i += 32)
        for (int j = 0; j < 4; ++j)
          t[j] = _mm256_fmadd_ps(
              _mm256_cvtepi32_ps(_mm256_cvtepi8_epi32(_mm_loadl_epi64((const __m128i *)(w + i + 8 * j)))),
              _mm256_loadu_ps(x + (size_t)r * K + i + 8 * j), t[j]);
      float v = hsum(_mm256_add_ps(_mm256_add_ps(t[0], t[1]), _mm256_add_ps(t[2], t[3]))) * s[cols[c]];
      if (v > best) best = v, ids[r] = cols[c];
    }
  });
}
}
