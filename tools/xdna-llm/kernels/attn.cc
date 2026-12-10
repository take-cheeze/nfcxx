// Attention on an attention core (chain_design.py): one KV head and its 6 query heads, for one decode step.
// Each kernel is built alone (-DK_<name>).  fp32 math as hostops.c's attn_rows, with bf16 MACs:
//   q, k: RMS norm * gain and RoPE in fp32 (three-product multiplies, relative error < 2^-16)
//   scores q.k: q (times 1/sqrt(128)) split into bf16 hi + lo, the cached k rounded to bf16
//   softmax online over blocks of 8 cached positions (fp32 exp), p split into hi + lo, v rounded to bf16
// The cache streams in as blocks of [8 positions][128] k then the same v (fp32, the host's layout too).
#include <aie_api/aie.hpp>
#include <stdint.h>

#define HD 128
#define NQ 6
#define BLK 8
// scratch: fp32 words of the core's h buffer
#define S_T0 0     // int32: first valid slot of the streamed blocks
#define S_T1 1     // int32: end slot (the current position's slot)
#define S_CS 32    // cos [128] | signed sin [128]
#define S_QH 288   // bf16 q * scale, hi [6][128] (384 words)
#define S_QL 672   // lo
#define S_KV 1056  // this position's k (normed, roped) and v: fp32 [2][128]
#define S_ACC 1312 // [6][128]
#define S_M 2080   // running max [6][8] (each head's value in 8 lanes: the softmax stays in vector registers;
#define S_L 2128   // running sum [6][8]; 1/sum after the last block           scalar fp32 is emulated in software)
// the config piece (from the per-token buffer): t0, t1 at word 32, the rope table at 64
#define P_HDR 32
#define P_CS 64

using v32 = aie::vector<float, 32>;
using b32 = aie::vector<bfloat16, 32>;
using a32 = aie::accum<accfloat, 32>;
using v16 = aie::vector<float, 16>;
using b16 = aie::vector<bfloat16, 16>;
using a16 = aie::accum<accfloat, 16>;
struct sp32 {
  b32 h, l;
};
static inline sp32 split(v32 a) {
  a32 acc;
  acc.from_vector(a);
  b32 h = acc.to_vector<bfloat16>();
  return {h, aie::msc(acc, h, aie::broadcast<bfloat16, 32>(1.0f)).to_vector<bfloat16>()};
}
static inline a32 mul3(sp32 a, sp32 b) { return aie::mac(aie::mac(aie::mul(a.h, b.h), a.h, b.l), a.l, b.h); }
static inline v32 fm(v32 a, v32 b) { return mul3(split(a), split(b)).to_vector<float>(); }
static inline b32 tobf(v32 a) {
  a32 acc;
  acc.from_vector(a);
  return acc.to_vector<bfloat16>();
}

extern "C" {

#ifdef K_ACP
// the config piece's header and rope table -> scratch
void acp_c(const float *__restrict p, float *__restrict sc) {
  sc[S_T0] = p[P_HDR];
  sc[S_T1] = p[P_HDR + 1];
  for (int i = 0; i < 2 * HD; i += 16) aie::store_v(sc + S_CS + i, aie::load_v<16>(p + P_CS + i));
}
#endif

#ifdef K_AIN
static float rsqrt_hd(float ss) {  // 1 / sqrt(ss / HD + 1e-6), two Newton steps after aie::invsqrt
  v16 a = aie::add(aie::mul(aie::broadcast<float, 16>(ss), 1.0f / HD).to_vector<float>(), 1e-6f);
  v16 y = aie::invsqrt(a);
  for (int k = 0; k < 2; k++) {
    v16 ay2 = aie::mul(aie::mul(a, y).to_vector<float>(), y).to_vector<float>();
    y = aie::mul(y, aie::sub(1.5f, aie::mul(ay2, 0.5f).to_vector<float>())).to_vector<float>();
  }
  return y[0];
}

// y = rope(x * rms(x)^-1 * g) * mul (cs: cos [128] then the signed sin [128])
static void norm_rope(const float *x, const float *g, const float *cs, bool scale, float mul, float *y) {
  a32 acc = aie::zeros<accfloat, 32>();
  for (int c = 0; c < 4; c++) {
    sp32 s = split(aie::load_v<32>(x + 32 * c));
    acc = aie::mac(aie::mac(aie::mac(acc, s.h, s.h), s.h, s.l), s.h, s.l);
  }
  float r = rsqrt_hd(aie::reduce_add(acc.to_vector<float>())) ;
  sp32 rs = split(aie::broadcast<float, 32>(r));
  v32 t[4];
  for (int c = 0; c < 4; c++)
    t[c] = fm(mul3(split(aie::load_v<32>(x + 32 * c)), rs).to_vector<float>(), aie::load_v<32>(g + 32 * c));
  v32 m = aie::broadcast<float, 32>(mul);
  for (int c = 0; c < 4; c++) {
    v32 v = aie::add(fm(t[c], aie::load_v<32>(cs + 32 * c)), fm(t[c ^ 2], aie::load_v<32>(cs + HD + 32 * c)));
    aie::store_v(y + 32 * c, scale ? fm(v, m) : v);
  }
}

// the record: r0 = q [6][128], k [128], v [128]; r1 = q gain [128], k gain [128]
void ain_c(const uint8_t *__restrict r0_, const uint8_t *__restrict r1_, float *__restrict sc) {
  aie::set_rounding(aie::rounding_mode::conv_even);
  const float *r0 = (const float *)r0_, *r1 = (const float *)r1_;
  const float *cs = sc + S_CS;
  float *tmp = sc + S_ACC;
  bfloat16 *qh = (bfloat16 *)(sc + S_QH), *ql = (bfloat16 *)(sc + S_QL);
  for (int h = 0; h < NQ; h++) {
    norm_rope(r0 + h * HD, r1, cs, true, 0.08838834764831845f, tmp);
    for (int c = 0; c < 4; c++) {
      sp32 s = split(aie::load_v<32>(tmp + 32 * c));
      aie::store_v(qh + h * HD + 32 * c, s.h);
      aie::store_v(ql + h * HD + 32 * c, s.l);
    }
  }
  norm_rope(r0 + NQ * HD, r1 + HD, cs, false, 1.0f, sc + S_KV);
  for (int i = 0; i < HD; i += 32) aie::store_v(sc + S_KV + HD + i, aie::load_v<32>(r0 + (NQ + 1) * HD + i));
  for (int i = 0; i < NQ * HD; i += 32) aie::store_v(sc + S_ACC + i, aie::zeros<float, 32>());
  for (int i = 0; i < NQ * BLK; i += 16) {
    aie::store_v(sc + S_M + i, aie::broadcast<float, 16>(-1e30f));
    aie::store_v(sc + S_L + i, aie::zeros<float, 16>());
  }
}
#endif

#ifdef K_ABLK
struct sp16 {
  b16 h, l;
};
static inline sp16 split16(v16 a) {
  a16 x;
  x.from_vector(a);
  b16 h = x.to_vector<bfloat16>();
  return {h, aie::msc(x, h, aie::broadcast<bfloat16, 16>(1.0f)).to_vector<bfloat16>()};
}
static inline v16 fms(sp16 a, sp16 b) { return aie::mac(aie::mac(aie::mul(a.h, b.h), a.h, b.l), a.l, b.h).to_vector<float>(); }
static inline v16 fm16(v16 a, v16 b) { return fms(split16(a), split16(b)); }

// exp(x) for x <= 0 in fp32: y = x log2(e) = n + f (n rounded, |f| <= 1/2), e^(f ln 2) from a degree-6 Taylor
// polynomial (|f ln 2| <= 0.347: relative error ~1e-7), 2^n added to the exponent bits
static inline v16 exp_le0(v16 x) {
  const sp16 l2e = split16(aie::broadcast<float, 16>(1.4426950408889634f));
  const sp16 ln2 = split16(aie::broadcast<float, 16>(0.6931471805599453f));
  v16 y = aie::max(fms(split16(x), l2e), -126.0f);
  aie::vector<int32, 16> n = aie::to_fixed<int32>(y, 0);  // nearest (the kernels set conv_even)
  sp16 t = split16(fms(split16(aie::sub(y, aie::to_float<float>(n, 0))), ln2));
  const float c[7] = {1.0f, 1.0f, 1.0f / 2, 1.0f / 6, 1.0f / 24, 1.0f / 120, 1.0f / 720};
  v16 p = aie::broadcast<float, 16>(c[6]);
  for (int k = 5; k >= 0; k--) p = aie::add(fms(split16(p), t), c[k]);
  return aie::add(p.cast_to<int32>(), aie::upshift(n, 23)).cast_to<float>();
}

// rows [nr][128] of k and v (fp32), rows [v0, v1) valid: scores, the online softmax, the weighted v sum
static void rows(const float *K, const float *V, int nr, int v0, int v1, float *sc, uint16_t *xs) {
  aie::set_rounding(aie::rounding_mode::conv_even);
  const bfloat16 *qh = (const bfloat16 *)(sc + S_QH), *ql = (const bfloat16 *)(sc + S_QL);
  bfloat16 *vb = (bfloat16 *)xs;
  alignas(32) float s[NQ * BLK];  // scores [head][slot]; invalid slots -1e30 (only stores: no scalar fp32 math)
  for (int i = 0; i < BLK; i++) {
    if (i >= nr) {
      for (int h = 0; h < NQ; h++) s[h * BLK + i] = -1e30f;
      continue;
    }
    b32 k[4];
    for (int c = 0; c < 4; c++) {
      k[c] = tobf(aie::load_v<32>(K + i * HD + 32 * c));
      aie::store_v(vb + i * HD + 32 * c, tobf(aie::load_v<32>(V + i * HD + 32 * c)));
    }
    bool ok = i >= v0 && i < v1;
    for (int h = 0; h < NQ; h++) {
      a32 a = aie::mul(aie::load_v<32>(qh + h * HD), k[0]);
      a = aie::mac(a, aie::load_v<32>(ql + h * HD), k[0]);
      for (int c = 1; c < 4; c++) {
        a = aie::mac(a, aie::load_v<32>(qh + h * HD + 32 * c), k[c]);
        a = aie::mac(a, aie::load_v<32>(ql + h * HD + 32 * c), k[c]);
      }
      s[h * BLK + i] = ok ? aie::reduce_add(a.to_vector<float>()) : -1e30f;
    }
  }
  // online softmax, two heads a 16-lane vector: m' = max(m, max s), p = exp(s - m'), l' = l alpha + sum p with
  // alpha = exp(m - m') (all six heads' in one vector)
  alignas(32) float pv[NQ * BLK], av[16];
  // (the three head pairs written out: their exps are independent chains the scheduler interleaves)
  v16 v[3], mn[3], dm = aie::zeros<float, 16>();
  for (int q = 0; q < 3; q++) {
    v[q] = aie::load_v<16>(s + 16 * q);
    v16 mo = aie::load_v<16>(sc + S_M + 16 * q);
    v16 bm = aie::concat(aie::broadcast<float, 8>(aie::reduce_max(v[q].extract<8>(0))),
                         aie::broadcast<float, 8>(aie::reduce_max(v[q].extract<8>(1))));
    mn[q] = aie::max(mo, bm);
    v16 d = aie::sub(mo, mn[q]);
    dm[2 * q] = d[0];
    dm[2 * q + 1] = d[8];
    aie::store_v(sc + S_M + 16 * q, mn[q]);
  }
  v16 e0 = exp_le0(aie::sub(v[0], mn[0])), e1 = exp_le0(aie::sub(v[1], mn[1]));
  v16 e2 = exp_le0(aie::sub(v[2], mn[2])), ea = exp_le0(dm);
  aie::store_v(pv, e0);
  aie::store_v(pv + 16, e1);
  aie::store_v(pv + 32, e2);
  aie::store_v(av, ea);
  for (int q = 0; q < NQ * BLK; q += 16) {
    v16 pe = aie::load_v<16>(pv + q);
    v16 al = aie::concat(aie::broadcast<float, 8>(av[q / 8]), aie::broadcast<float, 8>(av[q / 8 + 1]));
    v16 ps = aie::concat(aie::broadcast<float, 8>(aie::reduce_add(pe.extract<8>(0))),
                         aie::broadcast<float, 8>(aie::reduce_add(pe.extract<8>(1))));
    aie::store_v(sc + S_L + q, aie::add(fm16(aie::load_v<16>(sc + S_L + q), al), ps));
  }
  // acc' = acc alpha + sum_i p_i v_i: the four 32-dim accumulators of a head live, each p split once
  for (int h = 0; h < NQ; h++) {
    sp32 as = split(aie::broadcast<float, 32>(av[h]));
    float *acc = sc + S_ACC + h * HD;
    a32 a0 = mul3(split(aie::load_v<32>(acc)), as), a1 = mul3(split(aie::load_v<32>(acc + 32)), as);
    a32 a2 = mul3(split(aie::load_v<32>(acc + 64)), as), a3 = mul3(split(aie::load_v<32>(acc + 96)), as);
    for (int i = 0; i < nr; i++) {
      sp32 p = split(aie::broadcast<float, 32>(pv[h * BLK + i]));
      const bfloat16 *v = vb + i * HD;
      b32 v0 = aie::load_v<32>(v), v1 = aie::load_v<32>(v + 32), v2 = aie::load_v<32>(v + 64), v3 = aie::load_v<32>(v + 96);
      a0 = aie::mac(aie::mac(a0, p.h, v0), p.l, v0);
      a1 = aie::mac(aie::mac(a1, p.h, v1), p.l, v1);
      a2 = aie::mac(aie::mac(a2, p.h, v2), p.l, v2);
      a3 = aie::mac(aie::mac(a3, p.h, v3), p.l, v3);
    }
    aie::store_v(acc, a0.to_vector<float>());
    aie::store_v(acc + 32, a1.to_vector<float>());
    aie::store_v(acc + 64, a2.to_vector<float>());
    aie::store_v(acc + 96, a3.to_vector<float>());
  }
}
#endif

#ifdef K_ABLK
// streamed block b of nb, k [8][128] then v [8][128]; slots t0 .. t1 - 1 (of all the blocks) are valid.  After the
// last block: this position (its own k and v), then 1/sum.
void ablk_c(const uint8_t *__restrict k, const uint8_t *__restrict v, float *__restrict sc, uint16_t *__restrict xs,
            int32_t b, int32_t nb) {
  const int32_t *hd = (const int32_t *)sc;
  int t0 = hd[S_T0] - b * BLK, t1 = hd[S_T1] - b * BLK;
  rows((const float *)k, (const float *)v, BLK, t0 < 0 ? 0 : t0, t1 > BLK ? BLK : t1, sc, xs);
  if (b != nb - 1) return;
  rows(sc + S_KV, sc + S_KV + HD, 1, 0, 1, sc, xs);
  for (int q = 0; q < NQ * BLK; q += 16) {
    v16 l = aie::load_v<16>(sc + S_L + q);
    v16 r = aie::inv(l);
    for (int n = 0; n < 2; n++) r = fm16(r, aie::sub(2.0f, fm16(l, r)));  // Newton: r (2 - l r)
    aie::store_v(sc + S_L + q, r);
  }
}
#endif

#ifdef K_AOUT
// output piece i (16 words): 0..23 the attention output (bf16, head i/4, 32 dims), 24..39 this position's k, v
void aout_c(const float *__restrict sc, float *__restrict o, int32_t i) {
  aie::set_rounding(aie::rounding_mode::conv_even);
  if (i < 4 * NQ) {
    int h = i >> 2, c = i & 3;
    v32 v = mul3(split(aie::load_v<32>(sc + S_ACC + h * HD + 32 * c)), split(aie::broadcast<float, 32>(sc[S_L + h * BLK])))
                .to_vector<float>();
    aie::store_v((bfloat16 *)o, tobf(v));
  } else {
    aie::store_v(o, aie::load_v<16>(sc + S_KV + 16 * (i - 4 * NQ)));
  }
}
#endif
}
