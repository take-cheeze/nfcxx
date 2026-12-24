// Kernels of the fused PLaMo decode chain on XDNA2 (AIE2P); each is built alone (-DK_<name>).
// Vectors are fp32 in DDR, the GEMV input xin is bf16 in core memory.  The kernels that convert to bf16 set
// round-to-nearest-even: the core's default rounding mode is floor, which biased every GEMV input downward (~2e-3
// on the outputs, enough to flip near-tied greedy choices).
#include <aie_api/aie.hpp>
#include <stdint.h>

#define KC 512
#define ROWS 16
#define CODEB (ROWS * KC / 2)
#define PIECE 512
#define HID 2560
#define EPS 1e-6f
// state slots
#define S_SX 0   // sum of the bf16 GEMV input (the -136 fold)
#define S_SS 1   // sum of squares of the sublayer output (pass 1)
#define S_SS2 2  // sum of squares of the residual stream
#define S_R 3    // 1/rms of the sublayer output
#define S_R2 4   // 1/rms of the residual stream

// aie::invsqrt is an approximation; two Newton steps (vector fp32 ops) make it fp32-accurate.  Defined once (in
// K_NX's object) and called from K_RES's too: the core program memory is 16 KB.
float rsqrt_mean(float ss);
#ifdef K_NX
__attribute__((noinline)) float rsqrt_mean(float ss) {
  aie::vector<float, 16> a = aie::add(aie::mul(aie::broadcast<float, 16>(ss), 1.0f / HID).to_vector<float>(), EPS);
  aie::vector<float, 16> y = aie::invsqrt(a);
  for (int k = 0; k < 2; k++) {  // y = y (1.5 - 0.5 a y^2)
    aie::vector<float, 16> ay2 = aie::mul(aie::mul(a, y).to_vector<float>(), y).to_vector<float>();
    y = aie::mul(y, aie::sub(1.5f, aie::mul(ay2, 0.5f).to_vector<float>())).to_vector<float>();
  }
  return y[0];
}
#endif


// fp32 products from three bf16 products: a = a_hi + a_lo (bf16 each), a b ~ a_hi b_hi + a_hi b_lo + a_lo b_hi,
// relative error < 2^-16.  aie::mul on fp32 vectors spends nine bf16 products and its loops are latency-bound: the
// residual update took 11 cycles an element, 1.9 this way (32 lanes an iteration).
using v32 = aie::vector<float, 32>;
using b32 = aie::vector<bfloat16, 32>;
using a32 = aie::accum<accfloat, 32>;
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
static inline a32 sq3(a32 acc, sp32 a) { return aie::mac(aie::mac(aie::mac(acc, a.h, a.h), a.h, a.l), a.h, a.l); }
static inline float sum32(a32 a) { return aie::reduce_add(a.to_vector<float>()); }

extern "C" {

#ifdef K_GEMV
// acc[r] (+)= w_r . xin[kc*KC ...]; the last chunk applies the row scales stored after the codes.
void gemv_c(const uint8_t *__restrict w, const uint16_t *__restrict xin_, float *__restrict acc,
            const float *__restrict st, int32_t kc, int32_t nk) {
  const bfloat16 *__restrict x = (const bfloat16 *)xin_ + kc * KC;
  for (int r = 0; r < ROWS; r++) {
    const uint8_t *__restrict wr = w + r * (KC / 2);
    aie::accum<accfloat, 32> a = aie::zeros<accfloat, 32>();
    for (int k = 0; k < KC; k += 64) chess_prepare_for_pipelining chess_loop_range(KC / 64, ) {
      aie::vector<uint8, 32> b = aie::load_v<32>(wr + k / 2);
      aie::vector<uint16, 64> u = b.cast_to<uint4>().unpack<uint8>().unpack<uint16>();
      aie::vector<bfloat16, 64> wb = aie::bit_or((uint16)0x4300, u).cast_to<bfloat16>();
      aie::vector<bfloat16, 64> xv = aie::load_v<64>(x + k);
      a = aie::mac(a, wb.extract<32>(0), xv.extract<32>(0));
      a = aie::mac(a, wb.extract<32>(1), xv.extract<32>(1));
    }
    float s = aie::reduce_add(a.to_vector<float>());
    acc[r] = kc ? acc[r] + s : s;
  }
  if (kc == nk - 1) {
    aie::vector<float, 16> sc = aie::load_v<16>((const float *)(w + CODEB));
    aie::vector<float, 16> b = aie::mul(aie::broadcast<float, 16>(st[S_SX]), 136.0f).to_vector<float>();
    aie::store_v(acc, aie::mul(sc, aie::sub(aie::load_v<16>(acc), b)).to_vector<float>());
  }
}
#endif

#ifdef K_SILU
// 16 lanes: the same three-product fp32 multiply
using v16 = aie::vector<float, 16>;
using b16 = aie::vector<bfloat16, 16>;
using a16 = aie::accum<accfloat, 16>;
struct sp16 {
  b16 h, l;
};
static inline sp16 split16(v16 a) {
  a16 acc;
  acc.from_vector(a);
  b16 h = acc.to_vector<bfloat16>();
  return {h, aie::msc(acc, h, aie::broadcast<bfloat16, 16>(1.0f)).to_vector<bfloat16>()};
}
static inline v16 fms(sp16 a, sp16 b) {
  return aie::mac(aie::mac(aie::mul(a.h, b.h), a.h, b.l), a.l, b.h).to_vector<float>();
}
static inline v16 fm(v16 a, v16 b) { return fms(split16(a), split16(b)); }
static inline v16 fmc(v16 a, float c) { return fms(split16(a), split16(aie::broadcast<float, 16>(c))); }

// exp(-|g|) in fp32: 2^y with y = -|g| log2(e) = n + f, 2^f from a degree-8 Taylor polynomial (|f| < 1, ~1e-7),
// 2^n built in the exponent bits.  (aie::tanh / aie::exp2 return bf16: the SwiGLU was off by ~0.5% an element.)
static inline v16 exp_neg_abs(v16 g) {
  v16 y = aie::max(fmc(aie::abs(g), -1.4426950408889634f), -126.0f);
  aie::vector<int32, 16> n = aie::to_fixed<int32>(y, 0);
  sp16 t = split16(fmc(aie::sub(y, aie::to_float<float>(n, 0)), 0.6931471805599453f));
  const float c[9] = {1.0f, 1.0f, 1.0f / 2, 1.0f / 6, 1.0f / 24, 1.0f / 120, 1.0f / 720, 1.0f / 5040, 1.0f / 40320};
  v16 p = aie::broadcast<float, 16>(c[8]);
  for (int k = 7; k >= 0; k--) p = aie::add(fms(split16(p), t), c[k]);
  return fm(p, aie::upshift(aie::add(n, 127), 23).cast_to<float>());  // times 2^n: exact
}

// up[r] = silu(gate[r]) * up[r]
void silu_c(const float *__restrict gate, float *__restrict up) {
  v16 g = aie::load_v<16>(gate);
  v16 e = exp_neg_abs(g);
  v16 d = aie::add(e, 1.0f);
  v16 r = aie::inv(d);
  for (int k = 0; k < 2; k++) r = fm(r, aie::sub(2.0f, fm(d, r)));  // Newton: r = r (2 - d r)
  // sigmoid(g) = 1 / (1 + e^-g) for g >= 0, e^g / (1 + e^g) otherwise
  v16 sg = aie::select(fm(e, r), r, aie::ge(g, 0.0f));
  aie::store_v(up, fm(fm(g, sg), aie::load_v<16>(up)));
}
#endif

#ifdef K_CFG
void cfg_c(const float *__restrict p, int32_t *__restrict cfg) {
  aie::set_rounding(aie::rounding_mode::conv_even);  // for every kernel: the mode outlives a launch (first: floor)
  const int32_t *q = (const int32_t *)p;
  for (int i = 0; i < 20; i++) cfg[i] = q[i];  // CFGN
}
#endif

#ifdef K_LDBF
// a piece of 1024 bf16 (the attention output) -> xin[idx*1024 ...]
void ldbf_c(const float *__restrict p, uint16_t *__restrict xin, float *__restrict st, int32_t idx) {
  const bfloat16 *s = (const bfloat16 *)p;
  bfloat16 *d = (bfloat16 *)xin + idx * 2 * PIECE;
  aie::accum<accfloat, 32> a = aie::zeros<accfloat, 32>();
  const aie::vector<bfloat16, 32> one = aie::broadcast<bfloat16, 32>(1.0f);
  for (int i = 0; i < 2 * PIECE; i += 32) chess_prepare_for_pipelining {
    aie::vector<bfloat16, 32> v = aie::load_v<32>(s + i);
    aie::store_v(d + i, v);
    a = aie::mac(a, v, one);
  }
  float t = aie::reduce_add(a.to_vector<float>());
  st[S_SX] = idx ? st[S_SX] + t : t;
}
#endif

#ifdef K_LDF
// 512 fp32 -> bf16 xin[idx*512 ...] (round to nearest)
void ldf_c(const float *__restrict p, uint16_t *__restrict xin, float *__restrict st, int32_t idx) {
  aie::set_rounding(aie::rounding_mode::conv_even);  // the core default is floor: a downward bias on every input
  bfloat16 *d = (bfloat16 *)xin + idx * PIECE;
  a32 a = aie::zeros<accfloat, 32>();
  for (int i = 0; i < PIECE; i += 32) chess_prepare_for_pipelining {
    a32 v;
    v.from_vector(aie::load_v<32>(p + i));
    b32 b = v.to_vector<bfloat16>();
    aie::store_v(d + i, b);
    a = aie::add(a, b);
  }
  float t = sum32(a);
  st[S_SX] = idx ? st[S_SX] + t : t;
}
#endif

#ifdef K_SS
// sum of squares of a piece into st[S_SS]; copy (the first launch's embedding row): also h1 = p, into st[S_SS2]
void ss_c(const float *__restrict p, float *__restrict h1, float *__restrict st, int32_t idx, int32_t copy) {
  a32 a = aie::zeros<accfloat, 32>(), a2 = aie::zeros<accfloat, 32>();
  for (int i = 0; i < PIECE; i += 64) {  // two independent chains: the loop is latency-bound
    v32 v = aie::load_v<32>(p + i), v2 = aie::load_v<32>(p + i + 32);
    if (copy) {
      aie::store_v(h1 + idx * PIECE + i, v);
      aie::store_v(h1 + idx * PIECE + i + 32, v2);
    }
    a = sq3(a, split(v));
    a2 = sq3(a2, split(v2));
  }
  float t = sum32(aie::add(a, a2));
  int slot = copy ? S_SS2 : S_SS;
  st[slot] = idx ? st[slot] + t : t;
}
#endif

#ifdef K_RES
// h1 += o * rms(o)^-1 * g (g already holds offset + weight) for 256 elements a piece (256 o, then their 256 g); sums
// h1^2.  The residual is h1 itself: every GEMV core keeps the whole residual stream (the previous launch leaves it
// there, and the gathers' h is h1 drained)
void res_c(const float *__restrict p, float *__restrict h1, float *__restrict st, int32_t idx) {
  if (idx == 0) {
    st[S_R] = rsqrt_mean(st[S_SS]);
    st[S_SS2] = 0.0f;
  }
  sp32 r = split(aie::broadcast<float, 32>(st[S_R]));
  float *d = h1 + idx * (PIECE / 2);
  a32 a = aie::zeros<accfloat, 32>(), a2 = aie::zeros<accfloat, 32>();
  for (int i = 0; i < PIECE / 2; i += 64) {  // two independent 32-lane chains: the loop is latency-bound
    v32 t = mul3(split(aie::load_v<32>(p + i)), r).to_vector<float>();
    v32 t2 = mul3(split(aie::load_v<32>(p + i + 32)), r).to_vector<float>();
    a32 h, h2;
    h.from_vector(aie::load_v<32>(d + i));
    h2.from_vector(aie::load_v<32>(d + i + 32));
    v32 hv = aie::add(mul3(split(t), split(aie::load_v<32>(p + PIECE / 2 + i))), h).to_vector<float>();
    v32 hv2 = aie::add(mul3(split(t2), split(aie::load_v<32>(p + PIECE / 2 + i + 32))), h2).to_vector<float>();
    aie::store_v(d + i, hv);
    aie::store_v(d + i + 32, hv2);
    a = sq3(a, split(hv));
    a2 = sq3(a2, split(hv2));
  }
  a = aie::add(a, a2);
  st[S_SS2] += sum32(a);
}
#endif

#ifdef K_NX
// xin = bf16(h1 * rms(h1)^-1 * g); sums xin
void nx_c(const float *__restrict pg, const float *__restrict h1, uint16_t *__restrict xin, float *__restrict st,
          int32_t idx) {
  aie::set_rounding(aie::rounding_mode::conv_even);  // the core default is floor: a downward bias on every input
  if (idx == 0) {
    st[S_R2] = rsqrt_mean(st[S_SS2]);
    st[S_SX] = 0.0f;
  }
  sp32 r = split(aie::broadcast<float, 32>(st[S_R2]));
  const float *s = h1 + idx * PIECE;
  bfloat16 *d = (bfloat16 *)xin + idx * PIECE;
  a32 a = aie::zeros<accfloat, 32>();
  for (int i = 0; i < PIECE; i += 32) {
    v32 t = mul3(split(aie::load_v<32>(s + i)), r).to_vector<float>();
    b32 b = mul3(split(t), split(aie::load_v<32>(pg + i))).to_vector<bfloat16>();
    aie::store_v(d + i, b);
    a = aie::mac(a, b, aie::broadcast<bfloat16, 32>(1.0f));
  }
  st[S_SX] += sum32(a);
}
#endif

#ifdef K_EMIT
// 16 floats of the residual stream: this core's slice (80 rows), piece j
void emit_c(const float *__restrict h1, float *__restrict o, int32_t core, int32_t j) {
  aie::store_v(o, aie::load_v<16>(h1 + core * (HID / 32) + j * ROWS));
}
#endif


// ---- multi-row mode (prompt and verify passes, 8 tokens): the same cores, FIFOs and xclbin as the chain, so the
// decoder never switches hardware contexts (~4 ms each way).  x arrives as a config piece and then, per 512-wide K
// slice, 4 pieces of [k2 = 256][8 tokens][2] bf16; the chunks are kernels/gemm_rows.cc's [k2][16 rows][2 k] nibbles
// padded to the chain's 4160 B; the accumulators live in xin (40 groups x 8 tokens x 16 rows = 20 KB), the x slice
// in h1.
#define NT 8
#define GSZ (ROWS * NT)

#ifdef K_GEMMR
static inline aie::vector<float, 16> fold2(aie::accum<accfloat, 32> a) {  // lanes r*2+kk -> 16 rows
  aie::vector<float, 32> v = a.to_vector<float>();
  auto [p, q] = aie::interleave_unzip(v.extract<16>(0), v.extract<16>(1), 1);
  return aie::add(p, q);
}

// acc[g*GSZ + t*16 + row] (+)= w_row . x_t over this slice (also built as gemmr4_c, for the attention cores' 4096 B
// chunks)
#ifndef GEMMR_NAME
#define GEMMR_NAME gemmr_c
#endif
void GEMMR_NAME(const uint8_t *__restrict w, const float *__restrict xs, uint16_t *__restrict acc_, int32_t kc,
             int32_t g) {
  const uint32_t *__restrict x = (const uint32_t *)xs;
  float *__restrict o = (float *)acc_ + g * GSZ;
  for (int tq = 0; tq < NT / 4; tq++) {  // 4 tokens at a time: 4 live accumulators (AIE2P has 5; more spill)
    const uint32_t *__restrict xq = x + tq * 4;
    aie::accum<accfloat, 32> a0 = aie::zeros<accfloat, 32>(), a1 = a0, a2 = a0, a3 = a0;
    for (int k2 = 0; k2 < KC / 2; k2++) chess_prepare_for_pipelining chess_loop_range(KC / 2, ) {
      aie::vector<uint8, 16> b = aie::load_v<16>(w + k2 * 16);
      aie::vector<uint16, 32> u = b.cast_to<uint4>().unpack<uint8>().unpack<uint16>();
      aie::vector<bfloat16, 32> wv = aie::bit_or((uint16)0x4300, u).cast_to<bfloat16>();
      const uint32_t *xp = xq + k2 * NT;
      a0 = aie::mac(a0, wv, aie::broadcast<uint32, 16>(xp[0]).cast_to<bfloat16>());
      a1 = aie::mac(a1, wv, aie::broadcast<uint32, 16>(xp[1]).cast_to<bfloat16>());
      a2 = aie::mac(a2, wv, aie::broadcast<uint32, 16>(xp[2]).cast_to<bfloat16>());
      a3 = aie::mac(a3, wv, aie::broadcast<uint32, 16>(xp[3]).cast_to<bfloat16>());
    }
    aie::vector<float, 16> r[4] = {fold2(a0), fold2(a1), fold2(a2), fold2(a3)};
    for (int t = 0; t < 4; t++) {
      float *d = o + (tq * 4 + t) * ROWS;
      aie::store_v(d, kc ? aie::add(r[t], aie::load_v<16>(d)) : r[t]);
    }
  }
}
#endif

#ifdef K_LDX
// x piece idx (of 4) of the current K slice -> h1
void ldx_c(const float *__restrict p, float *__restrict h1, int32_t idx) {
  for (int i = 0; i < PIECE; i += 16) aie::store_v(h1 + idx * PIECE + i, aie::load_v<16>(p + i));
}
#endif

#ifdef K_EMITR
// group g, token t: 16 rows
void emitr_c(const uint16_t *__restrict acc, float *__restrict o, int32_t g, int32_t t) {
  aie::store_v(o, aie::load_v<16>((const float *)acc + g * GSZ + t * ROWS));
}
#endif

}
