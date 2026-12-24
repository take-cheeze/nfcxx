// Attention on an attention core (chain_design.py): one KV head and its 6 query heads, for one decode step.
// Each kernel is built alone (-DK_<name>).  fp32 math as hostops.c's attn_rows, with bf16 MACs:
//   q, k: RMS norm * gain and RoPE in fp32 (three-product multiplies, relative error < 2^-16)
//   scores q.k: q (times log2(e)/sqrt(128)) and k in bf16, fp32 accumulation
//   softmax online over blocks of 16 positions (fp32 2^x on log2-unit scores), p and v in bf16
// (a q or p lo half bought nothing the bf16 cache and output keep: --check is unchanged without them, a block 25%
// faster)
// The cache streams in as blocks of 16 positions (bf16, the host's layout too): k [64 dim pairs][16 positions][2]
// (a vector: 16 positions x a dim pair, so scores need no lane reductions), then v [16 positions][128]; the current
// position's block last: this position's k and v go into their slot there.
#include <aie_api/aie.hpp>
#include <stdint.h>

#define HD 128
#define NQ 6
#define KB 16
// scratch: fp32 words of the core's h buffer
#define S_T0 0     // int32: first valid slot of the streamed blocks
#define S_T1 1     // int32: the current position's slot (the last valid one)
#define S_CS 32    // cos [128] | signed sin [128]
#define S_QH 288   // bf16 q * scale [6][128] (384 words)
#define S_KV 1056  // this position's k (normed, roped) and v: bf16 [2][128] (128 words)
#define S_ACC 1312 // [6][128]
#define S_M 2080   // running max [6 heads][16 lanes, the same] (the softmax stays in vector registers: scalar fp32
#define S_L 2176   // running sum [6][16 lanes, partial sums]; 1/sum after the last block    is emulated in software)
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
  bfloat16 *qh = (bfloat16 *)(sc + S_QH);
  for (int h = 0; h < NQ; h++) {
    norm_rope(r0 + h * HD, r1, cs, true, 0.12751743082459868f, tmp);  // 1/sqrt(128) log2(e)
    for (int c = 0; c < 4; c++) aie::store_v(qh + h * HD + 32 * c, tobf(aie::load_v<32>(tmp + 32 * c)));
  }
  norm_rope(r0 + NQ * HD, r1 + HD, cs, false, 1.0f, tmp);
  bfloat16 *kv = (bfloat16 *)(sc + S_KV);
  for (int i = 0; i < HD; i += 32) {
    aie::store_v(kv + i, tobf(aie::load_v<32>(tmp + i)));
    aie::store_v(kv + HD + i, tobf(aie::load_v<32>(r0 + (NQ + 1) * HD + i)));
  }
  for (int i = 0; i < NQ * HD; i += 32) aie::store_v(sc + S_ACC + i, aie::zeros<float, 32>());
  for (int i = 0; i < NQ * KB; i += 32) {
    aie::store_v(sc + S_M + i, aie::broadcast<float, 32>(-1e30f));
    aie::store_v(sc + S_L + i, aie::zeros<float, 32>());
  }
}
#endif

#ifdef K_ABLK
// exp(x) for x <= 0 in fp32: y = x log2(e) = n + f (n rounded, |f| <= 1/2), e^(f ln 2) from a degree-6 Taylor
// polynomial (|f ln 2| <= 0.347: relative error ~1e-7), 2^n added to the exponent bits
extern "C++" {  // (a template: C++ linkage inside the extern "C" block)
// 2^x for x <= 0 in fp32: x = n + f (n rounded, |f| <= 1/2, exact), 2^f = e^(f ln 2) from a degree-5 Taylor
// polynomial (|f ln 2| <= 0.347: relative error < 3e-6), 2^n added to the exponent bits
template <unsigned N>
static inline aie::vector<float, N> exp2_le0(aie::vector<float, N> x) {
  using V = aie::vector<float, N>;
  using B = aie::vector<bfloat16, N>;
  using A = aie::accum<accfloat, N>;
  struct S {
    B h, l;
  };
  auto sp = [](V a) {
    A t;
    t.from_vector(a);
    B h = t.template to_vector<bfloat16>();
    return S{h, aie::msc(t, h, aie::broadcast<bfloat16, N>(1.0f)).template to_vector<bfloat16>()};
  };
  auto fms = [](S a, S b) { return aie::mac(aie::mac(aie::mul(a.h, b.h), a.h, b.l), a.l, b.h).template to_vector<float>(); };
  V y = aie::max(x, -126.0f);
  aie::vector<int32, N> n = aie::to_fixed<int32>(y, 0);  // nearest (the kernels set conv_even)
  S f = sp(aie::sub(y, aie::to_float<float>(n, 0)));
  const float c[6] = {1.0f, 0.6931471805599453f, 0.2402265069591007f, 0.05550410866482158f, 0.009618129107628477f,
                      0.0013333558146428443f};
  V p = aie::broadcast<float, N>(c[5]);
  for (int k = 4; k >= 0; k--) p = aie::add(fms(sp(p), f), c[k]);
  return aie::add(p.template cast_to<int32>(), aie::upshift(n, 23)).template cast_to<float>();
}
// 2^x for the p pass, no float <-> int conversions (they are emulated with shift/saturate mode switches): x + 1.5
// 2^23 rounds x to an integer n in the low mantissa bits (read as an int32), clamped at -126 as an integer;
// f = x - n in [-1/2, 1/2].  2^f: c5..c2 Horner steps take one bf16 product each (their rounding reaches 2^f below
// ~2e-5 relative: p only needs ~1e-4, the output is bf16), the last two three products.  x = -1e30 (an invalid
// slot) gives f = 0, n = -126: 2^-126, nothing next to the block's p >= 2^-8.
static inline v32 exp2_p(v32 x) {
  using A = a32;
  const float MAG = 12582912.0f;
  v32 t = aie::add(x, MAG);
  aie::vector<int32, 32> n = aie::max(aie::sub(t.cast_to<int32>(), (int32)0x4B400000), (int32)-126);
  A fa;
  fa.from_vector(aie::sub(x, aie::sub(t, MAG)));
  b32 fh = fa.to_vector<bfloat16>();
  b32 fl = aie::msc(fa, fh, aie::broadcast<bfloat16, 32>(1.0f)).to_vector<bfloat16>();
  A q;
  q.from_vector(aie::broadcast<float, 32>(0.009618129107628477f));
  q = aie::mac(q, aie::broadcast<bfloat16, 32>(0.0013333558146428443f), fh);
  b32 qh = q.to_vector<bfloat16>();
  q.from_vector(aie::broadcast<float, 32>(0.05550410866482158f));
  qh = aie::mac(q, qh, fh).to_vector<bfloat16>();
  q.from_vector(aie::broadcast<float, 32>(0.2402265069591007f));
  q = aie::mac(q, qh, fh);  // c2 + f (...), fp32 in the accumulator
  for (int k = 1; k >= 0; k--) {  // p = c_k + f p, three products
    A u;
    u.from_vector(q.to_vector<float>());
    b32 ph = u.to_vector<bfloat16>();
    b32 pl = aie::msc(u, ph, aie::broadcast<bfloat16, 32>(1.0f)).to_vector<bfloat16>();
    q.from_vector(aie::broadcast<float, 32>(k ? 0.6931471805599453f : 1.0f));
    q = aie::mac(aie::mac(aie::mac(q, ph, fh), ph, fl), pl, fh);
  }
  return aie::add(q.to_vector<float>().cast_to<int32>(), aie::upshift(n, 23)).cast_to<float>();
}
}

static inline v32 bcast16(v16 a, v16 b) { return aie::concat(a, b); }
static inline v16 fm16(v16 a, v16 b) { return fm(aie::concat(a, a), aie::concat(b, b)).extract<16>(0); }

// one block: k [64][16][2], v [16][128] bf16, slots [v0, v1) valid: scores, the online softmax, the weighted v sum.
// Scores and probabilities are [head][16 slots]; the running sums stay per lane until the last block.  Scores are in
// log2 units (q carries log2 e).  A head's running max moves only when a block's max exceeds it by more than 8 (p <=
// 2^8 otherwise): most blocks skip the rescale.
static void block(const bfloat16 *Kt, const bfloat16 *V, int v0, int v1, float *sc, const bfloat16 *const *qb) {
  aie::set_rounding(aie::rounding_mode::conv_even);
  alignas(64) float s[NQ * KB];
  alignas(64) static const int32_t iota[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
  aie::vector<int32, 16> io = aie::load_v<16>(iota);
  aie::mask<16> ok = aie::ge(io, v0) & aie::lt(io, v1);
  // scores, three heads at a time (three accumulator chains interleave): lanes (slot, dim parity)
  const v16 neg = aie::broadcast<float, 16>(-1e30f);
  for (int g = 0; g < NQ; g += 2) {  // two heads, four chains (even and odd dim pairs; 4 accumulators fit the
    // registers, a chain's MACs are latency-bound); q pairs pre-broadcast: loads only
    const bfloat16 *__restrict qa = qb[g], *__restrict qc = qb[g + 1];
    a32 A0 = aie::zeros<accfloat, 32>(), A1 = A0, B0 = A0, B1 = A0;
    for (int dp = 0; dp < 64; dp += 2) chess_prepare_for_pipelining {
      b32 k0 = aie::load_v<32>(Kt + dp * 32), k1 = aie::load_v<32>(Kt + dp * 32 + 32);
      A0 = aie::mac(A0, aie::load_v<32>(qa + dp * 32), k0);
      B0 = aie::mac(B0, aie::load_v<32>(qc + dp * 32), k0);
      A1 = aie::mac(A1, aie::load_v<32>(qa + dp * 32 + 32), k1);
      B1 = aie::mac(B1, aie::load_v<32>(qc + dp * 32 + 32), k1);
    }
    v32 ta = aie::add(A0.to_vector<float>(), A1.to_vector<float>());
    v32 tc = aie::add(B0.to_vector<float>(), B1.to_vector<float>());
    aie::store_v(s + g * KB, aie::select(neg, aie::add(aie::filter_even(ta, 1), aie::filter_odd(ta, 1)), ok));
    aie::store_v(s + (g + 1) * KB, aie::select(neg, aie::add(aie::filter_even(tc, 1), aie::filter_odd(tc, 1)), ok));
  }
  // online softmax, a head pair a 32-lane vector.  First the rare part, in memory (values live across a branch came
  // out wrong): a head's m moves to the block max if that exceeds it by more than 8; then l, acc *= 2^(m - m')
  for (int q = 0; q < NQ / 2; q++) {
    v32 x = aie::load_v<32>(s + 32 * q);
    v32 mo = aie::load_v<32>(sc + S_M + 32 * q);
    if (aie::gt(x, aie::add(mo, 8.0f)).empty()) continue;  // no score above m + 8: m stays (no lane reductions)
    v32 bm = bcast16(aie::broadcast<float, 16>(aie::reduce_max(x.extract<16>(0))),
                     aie::broadcast<float, 16>(aie::reduce_max(x.extract<16>(1))));
    aie::mask<32> chg = aie::gt(bm, aie::add(mo, 8.0f));
    v32 mn = aie::select(mo, bm, chg);
    aie::store_v(sc + S_M + 32 * q, mn);
    alignas(64) float av[32];
    v32 al = exp2_le0<32>(aie::sub(mo, mn));
    aie::store_v(av, al);
    aie::store_v(sc + S_L + 32 * q, fm(aie::load_v<32>(sc + S_L + 32 * q), al));
    for (int j = 0; j < 2; j++) {
      if (!chg.test(16 * j)) continue;
      sp32 as = split(aie::broadcast<float, 32>(av[16 * j]));
      float *acc = sc + S_ACC + (2 * q + j) * HD;
      for (int c = 0; c < 4; c++) aie::store_v(acc + 32 * c, mul3(split(aie::load_v<32>(acc + 32 * c)), as).to_vector<float>());
    }
  }
  // p = 2^(s - m) (0 in invalid slots), l += p
  alignas(64) bfloat16 ph[NQ * KB];
  for (int q = 0; q < NQ / 2; q++) {
    v32 e = exp2_p(aie::sub(aie::load_v<32>(s + 32 * q), aie::load_v<32>(sc + S_M + 32 * q)));
    aie::store_v(sc + S_L + 32 * q, aie::add(aie::load_v<32>(sc + S_L + 32 * q), e));
    aie::store_v(ph + 32 * q, tobf(e));
  }
  // acc += sum_i p_i v_i, the four 32-dim accumulators of a head live
  for (int h = 0; h < NQ; h++) {
    float *acc = sc + S_ACC + h * HD;
    a32 a0, a1, a2, a3;
    a0.from_vector(aie::load_v<32>(acc));
    a1.from_vector(aie::load_v<32>(acc + 32));
    a2.from_vector(aie::load_v<32>(acc + 64));
    a3.from_vector(aie::load_v<32>(acc + 96));
#pragma clang loop unroll_count(8)
    for (int i = 0; i < KB; i++) {
      b32 pH = aie::broadcast<bfloat16, 32>(ph[h * KB + i]);
      const bfloat16 *v = V + i * HD;
      a0 = aie::mac(a0, pH, aie::load_v<32>(v));
      a1 = aie::mac(a1, pH, aie::load_v<32>(v + 32));
      a2 = aie::mac(a2, pH, aie::load_v<32>(v + 64));
      a3 = aie::mac(a3, pH, aie::load_v<32>(v + 96));
    }
    aie::store_v(acc, a0.to_vector<float>());
    aie::store_v(acc + 32, a1.to_vector<float>());
    aie::store_v(acc + 64, a2.to_vector<float>());
    aie::store_v(acc + 96, a3.to_vector<float>());
  }
}

// streamed block b of nb: k [64][16][2], v [16][128] bf16; slots t0 .. t1 (of all the blocks) are valid, t1 this
// position's (its k and v from the scratch go in first).  After the last block: 1/sum.
// qx (the core's xin, 20 KB) and qt (4 KB): each head's q pairs broadcast to 32 lanes [64 dim pairs][32] bf16,
// heads 0-4 in qx, head 5 in qt, written at the first block (the scores loop then only loads)
void ablk_c(uint8_t *__restrict k, uint8_t *__restrict v, float *__restrict sc, uint16_t *__restrict qx,
            uint32_t *__restrict qt, int32_t b, int32_t nb) {
  const bfloat16 *qb[NQ];
  for (int h = 0; h < NQ; h++) qb[h] = h < 5 ? (const bfloat16 *)qx + h * 64 * 32 : (const bfloat16 *)qt;
  if (b == 0) {
    const uint32_t *qh = (const uint32_t *)(sc + S_QH);  // [head][dim pair]
    for (int h = 0; h < NQ; h++)
      for (int dp = 0; dp < 64; dp++)
        aie::store_v((bfloat16 *)qb[h] + dp * 32, aie::broadcast<uint32, 16>(qh[h * 64 + dp]).cast_to<bfloat16>());
  }
  const int32_t *hd = (const int32_t *)sc;
  int t0 = hd[S_T0] - b * KB, cur = hd[S_T1] - b * KB;
  if (cur < KB) {
    const uint32_t *kv = (const uint32_t *)(sc + S_KV);
    uint32_t *K32 = (uint32_t *)k;
    for (int dp = 0; dp < HD / 2; dp++) K32[dp * KB + cur] = kv[dp];
    for (int c = 0; c < HD; c += 32)
      aie::store_v((bfloat16 *)v + cur * HD + c, aie::load_v<32>((const bfloat16 *)(sc + S_KV) + HD + c));
  }
  block((const bfloat16 *)k, (const bfloat16 *)v, t0 < 0 ? 0 : t0, cur < KB ? cur + 1 : KB, sc, qb);
  if (b != nb - 1) return;
  alignas(64) float sum[16];
  for (int h = 0; h < NQ; h++) sum[h] = aie::reduce_add(aie::load_v<16>(sc + S_L + h * KB));
  for (int h = NQ; h < 16; h++) sum[h] = 1.0f;
  v16 l = aie::load_v<16>(sum), r = aie::inv(l);
  for (int n = 0; n < 2; n++) r = fm16(r, aie::sub(2.0f, fm16(l, r)));  // Newton: r (2 - l r)
  aie::store_v(sc + S_L, r);
}
#endif

#ifdef K_AOUT
// output piece i (16 words): 0..23 the attention output (bf16, head i/4, 32 dims), 24..31 this position's k, v (bf16)
void aout_c(const float *__restrict sc, float *__restrict o, int32_t i) {
  aie::set_rounding(aie::rounding_mode::conv_even);
  if (i < 4 * NQ) {
    int h = i >> 2, c = i & 3;
    v32 v = mul3(split(aie::load_v<32>(sc + S_ACC + h * HD + 32 * c)), split(aie::broadcast<float, 32>(sc[S_L + h])))
                .to_vector<float>();
    aie::store_v((bfloat16 *)o, tobf(v));
  } else {
    aie::store_v(o, aie::load_v<16>(sc + S_KV + 16 * (i - 4 * NQ)));
  }
}
#endif
}
