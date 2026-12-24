// Attention on an attention core (chain_design.py): one KV head and its 6 query heads, for one decode step.
// Each kernel is built alone (-DK_<name>).  fp32 math as hostops.c's attn_rows, with bf16 MACs:
//   q, k: RMS norm * gain and RoPE in fp32 (three-product multiplies, relative error < 2^-16)
//   scores q.k and the p-weighted sum of v: bfp16 8x8x8 matrix products (mac_8x8_8x8T, 512 MACs an instruction),
//   each operand a hi + lo pair of bfp16 (hi hi + lo hi + hi lo: as accurate as bf16 products; hi alone is ~6x worse)
//   softmax online over blocks of 16 positions (fp32 2^x on log2-unit scores, 64 lanes)
// The cache streams in as blocks of 16 positions (bf16, the host's layout too): k then v, each [16 dim groups]
// [16 positions][8 dims] (half a dim group is an 8 x 8 operand); the current position's block last: this position's k
// and v go into their slot there.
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
#define S_ACC 1312 // [16 dim groups][8 heads][8 dims] (heads 6, 7: zero)
#define S_M 2336   // running max [8 heads][8 lanes, the same]
#define S_L 2400   // running sum [8 heads][8 lanes, partial sums]; 1/sum after the last block (scalar fp32 is soft-float)
// the config piece (from the per-token buffer): t0, t1 at word 32, the rope table at 64
#define P_HDR 32
#define P_CS 64

using v32 = aie::vector<float, 32>;
using b32 = aie::vector<bfloat16, 32>;
using a32 = aie::accum<accfloat, 32>;
using v16 = aie::vector<float, 16>;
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

// bfp16: 8 values share an exponent, 8-bit mantissas; mac_8x8_8x8T multiplies [8][8] by [8][8] transposed (512 MACs)
using bfp64 = aie::block_vector<bfp16ebs8, 64>;
using af64 = aie::accum<accfloat, 64>;
using v64f = aie::vector<float, 64>;
using bfpin = aie::block_vector_input_buffer_stream<bfp16ebs8, 64>;
using bfpout = aie::block_vector_output_buffer_stream<bfp16ebs8, 64>;

// the bfp16 of what h left of a (h times the identity is h in fp32)
static inline bfp64 lo(af64 a, bfp64 h, bfp64 id) { return af64(msc_8x8_8x8T(h, id, a)).to_vector<bfp16ebs8>(); }
static inline bfp64 ident() {
  alignas(64) static const float I[72] = {1, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 1,
                                          0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0,
                                          0, 0, 0, 0, 0, 0, 0, 1};
  return af64(aie::load_v<64>(I)).to_vector<bfp16ebs8>();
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
  for (int i = 0; i < 8 * HD; i += 32) aie::store_v(sc + S_ACC + i, aie::zeros<float, 32>());
  for (int i = 0; i < 64; i += 32) {  // heads 6 and 7 (q = 0: all scores 0) keep m = 0
    aie::store_v(sc + S_L + i, aie::zeros<float, 32>());
    aie::store_v(sc + S_M + i, aie::broadcast<float, 32>(-1e30f));
  }
  aie::store_v(sc + S_M + 8 * NQ, aie::zeros<float, 16>());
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
template <unsigned N>
static inline aie::accum<accfloat, N> exp2_p(aie::vector<float, N> x) {
  using A = aie::accum<accfloat, N>;
  using B = aie::vector<bfloat16, N>;
  auto bc = [](float c) { return aie::broadcast<bfloat16, N>((bfloat16)c); };
  auto fc = [](float c) { A a; a.from_vector(aie::broadcast<float, N>(c)); return a; };
  const float MAG = 12582912.0f;
  aie::vector<float, N> t = aie::add(x, MAG);
  aie::vector<int32, N> n = aie::max(aie::sub(t.template cast_to<int32>(), (int32)0x4B400000), (int32)-126);
  A fa;
  fa.from_vector(aie::sub(x, aie::sub(t, MAG)));
  B fh = fa.template to_vector<bfloat16>();
  B fl = aie::msc(fa, fh, bc(1.0f)).template to_vector<bfloat16>();
  A q = aie::mac(fc(0.009618129107628477f), bc(0.0013333558146428443f), fh);
  q = aie::mac(fc(0.05550410866482158f), q.template to_vector<bfloat16>(), fh);
  q = aie::mac(fc(0.2402265069591007f), q.template to_vector<bfloat16>(), fh);
  for (int k = 1; k >= 0; k--) {  // p = c_k + f p, three products
    B ph = q.template to_vector<bfloat16>();
    B pl = aie::msc(q, ph, bc(1.0f)).template to_vector<bfloat16>();
    q = aie::mac(aie::mac(aie::mac(fc(k ? 0.6931471805599453f : 1.0f), ph, fh), ph, fl), pl, fh);
  }
  A r;
  r.from_vector(aie::add(q.template to_vector<float>().template cast_to<int32>(), aie::upshift(n, 23)).template cast_to<float>());
  return r;
}
}

static inline v16 fm16(v16 a, v16 b) { return fm(aie::concat(a, a), aie::concat(b, b)).extract<16>(0); }

// the rare part of the softmax: a head's m moves to the block max if that exceeds it by more than 8, and its l and
// acc shrink by 2^(m - m')
static __attribute__((noinline)) void rescale(const float *s, float *sc) {
  alignas(64) float al[16];
  aie::store_v(al, aie::zeros<float, 16>());
  for (int h = 0; h < NQ; h++) {
    aie::vector<float, 8> mo = aie::load_v<8>(sc + S_M + 8 * h);
    aie::vector<float, 8> bm = aie::broadcast<float, 8>(aie::reduce_max(aie::concat(aie::load_v<8>(s + 8 * h), aie::load_v<8>(s + 64 + 8 * h))));
    aie::mask<16> up = aie::gt(aie::concat(bm, bm), aie::add(aie::concat(mo, mo), 8.0f));
    v16 mn = aie::select(aie::concat(mo, mo), aie::concat(bm, bm), up);
    v16 a = exp2_le0<16>(aie::sub(aie::concat(mo, mo), mn));
    aie::store_v(sc + S_M + 8 * h, mn.extract<8>(0));
    aie::store_v(sc + S_L + 8 * h, fm16(aie::concat(aie::load_v<8>(sc + S_L + 8 * h), mo), a).extract<8>(0));
    sp32 as = split(aie::concat(a, a));
    float *acc = sc + S_ACC + h * 8;
    for (int g = 0; g < HD / 8; g += 4, acc += 256) {
      v32 x = aie::concat(aie::load_v<8>(acc), aie::load_v<8>(acc + 64), aie::load_v<8>(acc + 128), aie::load_v<8>(acc + 192));
      v32 y = mul3(split(x), as).to_vector<float>();
      aie::store_v(acc, y.extract<8>(0));
      aie::store_v(acc + 64, y.extract<8>(1));
      aie::store_v(acc + 128, y.extract<8>(2));
      aie::store_v(acc + 192, y.extract<8>(3));
    }
  }
}

// one block: k, v [16 dim groups][16 positions][8 dims] bf16, slots [v0, v1) valid: scores, the online softmax, the
// weighted v sum.  Everything is [8 heads][8 positions] twice (the half blocks): what mac_8x8_8x8T makes of
// q [8 heads][8 dims] and k, a 64-lane vector for the softmax, and P for the v sum.  The running sums stay per lane
// until the last block.  Scores are in log2 units (q carries log2 e).  A head's running max moves only when a
// block's max exceeds it by more than 8 (p <= 2^8 otherwise): most blocks skip the rescale.
static void block(const bfloat16 *__restrict K, const bfloat16 *__restrict V, int v0, int v1, float *__restrict sc,
                  const uint16_t *qb, bfp16ebs8 *__restrict vb) {
  alignas(64) float s[128];
  if (v0 > KB) v0 = KB;
  uint32_t ok = ((1u << v1) - 1) & ~((1u << v0) - 1), o0 = (ok & 255) * 0x01010101u, o1 = (ok >> 8) * 0x01010101u;
  const v64f neg = aie::broadcast<float, 64>(-1e30f);
  bfpin qs((const bfp16ebs8 *)qb);
  const bfp64 id = ident();
  // the half blocks (and v's below) are written out: a loop over them that picks its accumulator by index came out
  // wrong from Peano, and slow
  af64 S0 = aie::zeros<accfloat, 64>(), S1 = S0;
  for (int g = 0; g < HD / 8; g++) chess_prepare_for_pipelining {
    bfp64 q = qs.pop();
    bfp64 ql = qs.pop();
    {
      af64 kf(aie::load_v<64>(K));
      K += 64;
      bfp64 kh = kf.to_vector<bfp16ebs8>();
      S0 = mac_8x8_8x8T(q, kh, S0);
      S0 = mac_8x8_8x8T(ql, kh, S0);
      S0 = mac_8x8_8x8T(q, lo(kf, kh, id), S0);
    }
    {
      af64 kf(aie::load_v<64>(K));
      K += 64;
      bfp64 kh = kf.to_vector<bfp16ebs8>();
      S1 = mac_8x8_8x8T(q, kh, S1);
      S1 = mac_8x8_8x8T(ql, kh, S1);
      S1 = mac_8x8_8x8T(q, lo(kf, kh, id), S1);
    }
  }
  v64f x0 = aie::select(neg, S0.to_vector<float>(), aie::mask<64>::from_uint32(o0, o0));
  v64f x1 = aie::select(neg, S1.to_vector<float>(), aie::mask<64>::from_uint32(o1, o1));
  aie::store_v(s, x0);
  aie::store_v(s + 64, x1);
  if (!aie::gt(aie::max(x0, x1), aie::add(aie::load_v<64>(sc + S_M), 8.0f)).empty()) rescale(s, sc);
  v64f m = aie::load_v<64>(sc + S_M);
  af64 e0 = exp2_p<64>(aie::sub(aie::load_v<64>(s), m)), e1 = exp2_p<64>(aie::sub(aie::load_v<64>(s + 64), m));
  aie::store_v(sc + S_L, aie::add(aie::add(e0, e1), aie::load_v<64>(sc + S_L)).to_vector<float>());
  bfp64 P0 = e0.to_vector<bfp16ebs8>(), P1 = e1.to_vector<bfp16ebs8>();
  bfp64 L0 = lo(e0, P0, id), L1 = lo(e1, P1, id);
  // acc += P V: v transposed to [8 dims][8 positions], hi + lo; converted first (one loop has too few accumulator
  // registers for the conversions and the sums: it does not pipeline)
  {
    bfpout vo(vb);
    for (int g = 0; g < HD / 8; g += 4, V += 512)
      for (int j = 0; j < 2; j++) {
        af64 f0(aie::transpose(aie::load_v<64>(V + j * 64 + 0), 8, 8));
        bfp64 h0 = f0.to_vector<bfp16ebs8>();
        vo.push(h0);
        af64 f1(aie::transpose(aie::load_v<64>(V + j * 64 + 128), 8, 8));
        bfp64 h1 = f1.to_vector<bfp16ebs8>();
        vo.push(h1);
        af64 f2(aie::transpose(aie::load_v<64>(V + j * 64 + 256), 8, 8));
        bfp64 h2 = f2.to_vector<bfp16ebs8>();
        vo.push(h2);
        af64 f3(aie::transpose(aie::load_v<64>(V + j * 64 + 384), 8, 8));
        bfp64 h3 = f3.to_vector<bfp16ebs8>();
        vo.push(h3);
        vo.push(lo(f0, h0, id));
        vo.push(lo(f1, h1, id));
        vo.push(lo(f2, h2, id));
        vo.push(lo(f3, h3, id));
      }
  }
  bfpin vi(vb);
  const float *__restrict ai = sc + S_ACC;
  float *__restrict ao = sc + S_ACC;
  for (int g = 0; g < HD / 8; g += 4) {  // 4 dim groups' chains interleaved: a chain's MACs are latency-bound
    af64 a0(aie::load_v<64>(ai + 0));
    af64 a1(aie::load_v<64>(ai + 64));
    af64 a2(aie::load_v<64>(ai + 128));
    af64 a3(aie::load_v<64>(ai + 192));
    ai += 256;
    bfp64 h00 = vi.pop();
    bfp64 h01 = vi.pop();
    bfp64 h02 = vi.pop();
    bfp64 h03 = vi.pop();
    a0 = mac_8x8_8x8T(P0, h00, a0);
    a1 = mac_8x8_8x8T(P0, h01, a1);
    a2 = mac_8x8_8x8T(P0, h02, a2);
    a3 = mac_8x8_8x8T(P0, h03, a3);
    a0 = mac_8x8_8x8T(L0, h00, a0);
    a1 = mac_8x8_8x8T(L0, h01, a1);
    a2 = mac_8x8_8x8T(L0, h02, a2);
    a3 = mac_8x8_8x8T(L0, h03, a3);
    bfp64 l00 = vi.pop();
    bfp64 l01 = vi.pop();
    bfp64 l02 = vi.pop();
    bfp64 l03 = vi.pop();
    a0 = mac_8x8_8x8T(P0, l00, a0);
    a1 = mac_8x8_8x8T(P0, l01, a1);
    a2 = mac_8x8_8x8T(P0, l02, a2);
    a3 = mac_8x8_8x8T(P0, l03, a3);
    bfp64 h10 = vi.pop();
    bfp64 h11 = vi.pop();
    bfp64 h12 = vi.pop();
    bfp64 h13 = vi.pop();
    a0 = mac_8x8_8x8T(P1, h10, a0);
    a1 = mac_8x8_8x8T(P1, h11, a1);
    a2 = mac_8x8_8x8T(P1, h12, a2);
    a3 = mac_8x8_8x8T(P1, h13, a3);
    a0 = mac_8x8_8x8T(L1, h10, a0);
    a1 = mac_8x8_8x8T(L1, h11, a1);
    a2 = mac_8x8_8x8T(L1, h12, a2);
    a3 = mac_8x8_8x8T(L1, h13, a3);
    bfp64 l10 = vi.pop();
    bfp64 l11 = vi.pop();
    bfp64 l12 = vi.pop();
    bfp64 l13 = vi.pop();
    a0 = mac_8x8_8x8T(P1, l10, a0);
    a1 = mac_8x8_8x8T(P1, l11, a1);
    a2 = mac_8x8_8x8T(P1, l12, a2);
    a3 = mac_8x8_8x8T(P1, l13, a3);
    aie::store_v(ao + 0, a0.to_vector<float>());
    aie::store_v(ao + 64, a1.to_vector<float>());
    aie::store_v(ao + 128, a2.to_vector<float>());
    aie::store_v(ao + 192, a3.to_vector<float>());
    ao += 256;
  }
}

// streamed block b of nb: k, v [16 dim groups][16 positions][8 dims] bf16; slots t0 .. t1 (of all the blocks) are valid, t1 this
// position's (its k and v from the scratch go in first).  After the last block: 1/sum.
// qx (the core's xin, 20 KB): q as bfp16 [16 dim groups][hi, lo][8 heads][8 dims], written at the first block; at
// 4 KB, the block's v converted
void ablk_c(uint8_t *__restrict k, uint8_t *__restrict v, float *__restrict sc, uint16_t *__restrict qx,
            int32_t b, int32_t nb) {
  aie::set_rounding(aie::rounding_mode::conv_even);
  if (b == 0) {  // heads 6 and 7: zero
    const bfloat16 *qh = (const bfloat16 *)(sc + S_QH);
    alignas(64) bfloat16 t[64];
    aie::store_v(t + 32, aie::zeros<bfloat16, 32>());
    bfpout qs((bfp16ebs8 *)qx);
    for (int g = 0; g < HD / 8; g++) {
      for (int h = 0; h < NQ; h++) aie::store_v(t + h * 8, aie::load_v<8>(qh + h * HD + g * 8));
      af64 qf(aie::load_v<64>(t));
      bfp64 h = qf.to_vector<bfp16ebs8>();
      qs.push(h);
      qs.push(lo(qf, h, ident()));
    }
  }
  const int32_t *hd = (const int32_t *)sc;
  int t0 = hd[S_T0] - b * KB, cur = hd[S_T1] - b * KB;
  if (cur < KB) {
    const bfloat16 *kv = (const bfloat16 *)(sc + S_KV);
    for (int g = 0; g < HD / 8; g++) {
      aie::store_v((bfloat16 *)k + (g * KB + cur) * 8, aie::load_v<8>(kv + g * 8));
      aie::store_v((bfloat16 *)v + (g * KB + cur) * 8, aie::load_v<8>(kv + HD + g * 8));
      // v's bfp16 blocks run over 8 positions: what a dropped draft left after this one would change their exponents
      for (int t = cur + 1; t < KB; t++) aie::store_v((bfloat16 *)v + (g * KB + t) * 8, aie::zeros<bfloat16, 8>());
    }
  }
  block((const bfloat16 *)k, (const bfloat16 *)v, t0 < 0 ? 0 : t0, cur < KB ? cur + 1 : KB, sc, qx,
        (bfp16ebs8 *)(qx + 2048));
  if (b != nb - 1) return;
  alignas(64) float sum[16];
  for (int h = 0; h < NQ; h++) sum[h] = aie::reduce_add(aie::load_v<8>(sc + S_L + h * 8));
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
    const float *p = sc + S_ACC + c * 4 * 64 + h * 8;
    v32 a = aie::concat(aie::load_v<8>(p), aie::load_v<8>(p + 64), aie::load_v<8>(p + 128), aie::load_v<8>(p + 192));
    v32 v = mul3(split(a), split(aie::broadcast<float, 32>(sc[S_L + h])))
                .to_vector<float>();
    aie::store_v((bfloat16 *)o, tobf(v));
  } else {
    aie::store_v(o, aie::load_v<16>(sc + S_KV + 16 * (i - 4 * NQ)));
  }
}
#endif
}
