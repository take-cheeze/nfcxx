// Kernels of the fused multi-row chain (rows_design.py): 16 tokens (rows) a launch.  A core holds the accumulators of
// its rows of a matrix, [group][16 tokens][16 rows] fp32, and its 80 rows of the residual stream in the same layout.
// The GEMMs are bfp16 matrix products (mac_8x8_8x8T, 512 MACs an instruction): int4 codes are exact as mantissas, the
// bf16 inputs are a hi + lo pair.  A GEMM input comes as [k/8][16 tokens][8 k] bf16.  Each kernel is built alone (-DK_<name>).
#include <aie_api/aie.hpp>
#include <stdint.h>

#define KC 512
#define ROWS 16
#define CODEB (ROWS * KC / 2)
#define PIECE 512
#define HID 2560
#define NT 16
#define GSZ (ROWS * NT)
#define XP 288  // fp32 words of a piece's 8 tokens in bfp16: 8 blocks x 2 x 72 bytes
#define XH (8 * XP)  // of a K slice's
#define GH 5  // groups of a HID vector a core owns
#define EPS 1e-6f
// a core's vectors are one buffer (a kernel used on two buffers is linked twice): accumulators, residual stream, gains
#define M_H (21 * GSZ)
#define M_GB (M_H + GH * GSZ)
#define S_R 0  // state: 1/rms of each token

using v16 = aie::vector<float, 16>;
using b16 = aie::vector<bfloat16, 16>;
using a16 = aie::accum<accfloat, 16>;
using a32 = aie::accum<accfloat, 32>;
// fp32 products from three bf16 products (chain.cc)
struct sp16 {
  b16 h, l;
};
static inline sp16 split16(v16 a) {
  a16 acc;
  acc.from_vector(a);
  b16 h = acc.to_vector<bfloat16>();
  return {h, aie::msc(acc, h, aie::broadcast<bfloat16, 16>(1.0f)).to_vector<bfloat16>()};
}
static inline a16 fma3(sp16 a, sp16 b) { return aie::mac(aie::mac(aie::mul(a.h, b.h), a.h, b.l), a.l, b.h); }
static inline v16 fms(sp16 a, sp16 b) { return fma3(a, b).to_vector<float>(); }
static inline v16 fm(v16 a, v16 b) { return fms(split16(a), split16(b)); }
static inline v16 fmc(v16 a, float c) { return fm(a, aie::broadcast<float, 16>(c)); }

using bfp64 = aie::block_vector<bfp16ebs8, 64>;
using af64 = aie::accum<accfloat, 64>;

extern "C" {

#ifdef K_RCFG
void rcfg_c(const float *__restrict p, int32_t *__restrict cfg) {
  aie::set_rounding(aie::rounding_mode::conv_even);  // for every kernel: the mode outlives a launch (first: floor)
  for (int i = 0; i < 16; i++) cfg[i] = ((const int32_t *)p)[i];
}
#endif

#ifdef K_PICK
// piece idx of a vector that holds n floats a core, core-major: this core's part -> m + off
void pick_c(const float *__restrict p, float *__restrict m, int32_t off, int32_t idx, int32_t core, int32_t n) {
  float *__restrict d = m + off;
  int lo = core * n - idx * PIECE;  // of this core's part, in the piece
  for (int i = 0; i < PIECE; i += 16)
    if (i >= lo && i < lo + n) aie::store_v(d + (i - lo), aie::load_v<16>(p + i));
}
#endif

#ifdef K_LDXS
// x piece idx (of 8) of a K slice -> [2 x 8 tokens][64 blocks of 8 tokens x 8 k] bfp16 hi, lo
void ldxs_c(const float *__restrict p, float *__restrict x, int32_t idx) {
  aie::set_rounding(aie::rounding_mode::conv_even);
  alignas(64) static const float I[72] = {1, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 1,
                                          0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0,
                                          0, 0, 0, 0, 0, 0, 0, 1};
  const bfp64 id = af64(aie::load_v<64>(I)).to_vector<bfp16ebs8>();
  for (int th = 0; th < NT / 8; th++) {
    const bfloat16 *__restrict s = (const bfloat16 *)p + th * 64;
    aie::block_vector_output_buffer_stream<bfp16ebs8, 64> o((bfp16ebs8 *)(x + th * XH + idx * XP));
    for (int i = 0; i < 2 * PIECE; i += 8 * NT) {
      af64 a(aie::load_v<64>(s + i));
      bfp64 h = a.to_vector<bfp16ebs8>();
      o.push(h);
      o.push(af64(msc_8x8_8x8T(h, id, a)).to_vector<bfp16ebs8>());
    }
  }
}
#endif

#ifdef K_GEMMS
// acc[g] (+)= w . x over slice kc, as [2 x 8 tokens][2 halves of 8 rows][8 tokens][8]; after the last slice, times
// the row scales, [16 tokens][16 rows].  w: [64][2 halves][8 rows][8 k] int4
void gemms_c(const uint8_t *__restrict w, const float *__restrict xs, float *__restrict acc, int32_t kc, int32_t nk,
             int32_t g) {
  // the block exponent that makes a mantissa m the value m: 64.0's
  const v64bfp16ebs8 one = af64(aie::broadcast<float, 64>(64.0f)).to_vector<bfp16ebs8>();
  sp16 sc = split16(aie::load_v<16>((const float *)(w + CODEB)));
  for (int th = 0; th < NT / 8; th++) {
    float *__restrict o = acc + g * GSZ + th * 128;
    af64 a0 = aie::zeros<accfloat, 64>(), a1 = a0;
    if (kc) {
      a0 = af64(aie::load_v<64>(o));
      a1 = af64(aie::load_v<64>(o + 64));
    }
    aie::block_vector_input_buffer_stream<bfp16ebs8, 64> xi((const bfp16ebs8 *)(xs + th * XH));
    const uint8_t *__restrict wp = w;
    for (int k = 0; k < KC / 8; k++) chess_prepare_for_pipelining chess_loop_range(KC / 8, ) {
      bfp64 xh = xi.pop();
      bfp64 xl = xi.pop();
      aie::vector<int8, 64> m0 = aie::load_v<32>(wp).cast_to<int4>().unpack();
      aie::vector<int8, 64> m1 = aie::load_v<32>(wp + 32).cast_to<int4>().unpack();
      wp += 64;
      v64bfp16ebs8 w0 = insert(one, (v64int8)m0), w1 = insert(one, (v64int8)m1);
      a0 = mac_8x8_8x8T(xh, w0, a0);
      a1 = mac_8x8_8x8T(xh, w1, a1);
      a0 = mac_8x8_8x8T(xl, w0, a0);
      a1 = mac_8x8_8x8T(xl, w1, a1);
    }
    aie::store_v(o, a0.to_vector<float>());
    aie::store_v(o + 64, a1.to_vector<float>());
    if (kc != nk - 1) continue;
    alignas(64) float t[128];
    for (int i = 0; i < 128; i += 16) aie::store_v(t + i, aie::load_v<16>(o + i));
    for (int i = 0; i < 8; i++)
      aie::store_v(o + i * ROWS, fms(split16(aie::concat(aie::load_v<8>(t + i * 8), aie::load_v<8>(t + 64 + i * 8))), sc));
  }
}
#endif

#ifdef K_PSS
// the sums of squares of this core's part of a HID vector (at m + off), by token
void pss_c(const float *__restrict m, float *__restrict o, int32_t off) {
  const float *__restrict v = m + off;
  aie::store_v(o, aie::zeros<float, 16>());
  for (int t = 0; t < NT; t++) {
    a16 a = aie::zeros<accfloat, 16>();
    for (int g = 0; g < GH; g++) {
      sp16 x = split16(aie::load_v<16>(v + g * GSZ + t * ROWS));
      a = aie::mac(aie::mac(aie::mac(a, x.h, x.h), x.h, x.l), x.h, x.l);
    }
    o[t] = aie::reduce_add(a.to_vector<float>());
  }
}
#endif

#ifdef K_RMSI
// every core's sums ([32][16]) -> 1/rms of each token (invsqrt and two Newton steps)
void rmsi_c(const float *__restrict p, float *__restrict st) {
  v16 s = aie::load_v<16>(p);
  for (int i = 16; i < PIECE; i += 16) s = aie::add(s, aie::load_v<16>(p + i));
  v16 a = aie::add(fmc(s, 1.0f / HID), EPS), y = aie::invsqrt(a);
  for (int k = 0; k < 2; k++) y = fm(y, aie::sub(1.5f, fmc(fm(fm(a, y), y), 0.5f)));
  aie::store_v(st + S_R, y);
}
#endif

#ifdef K_RESR
// h += o * rms(o)^-1 * gain[gi]
void resr_c(float *m, const float *st, int32_t gi) {
  const float *__restrict o = m, *__restrict gb = m + M_GB;
  float *__restrict h = m + M_H;
  for (int g = 0; g < GH; g++) {
    sp16 gain = split16(aie::load_v<16>(gb + gi * GH * ROWS + g * ROWS));
    for (int t = 0; t < NT; t++) {
      int i = g * GSZ + t * ROWS;
      v16 v = fms(split16(aie::load_v<16>(o + i)), split16(aie::broadcast<float, 16>(st[S_R + t])));
      aie::store_v(h + i, aie::add(fma3(split16(v), gain), aie::load_v<16>(h + i)).to_vector<float>());
    }
  }
}
#endif

#ifdef K_NXR
// group g of the next matrix's input: h * rms(h)^-1 * gain[gi], bf16 [16 tokens][16] at the start of acc[g]
void nxr_c(float *m, const float *st, int32_t g, int32_t gi) {
  const float *__restrict h = m + M_H, *__restrict gb = m + M_GB;
  float *__restrict acc = m;
  aie::set_rounding(aie::rounding_mode::conv_even);
  sp16 gain = split16(aie::load_v<16>(gb + gi * GH * ROWS + g * ROWS));
  bfloat16 *d = (bfloat16 *)(acc + g * GSZ);
  for (int t = 0; t < NT; t++) {
    v16 v = fms(split16(aie::load_v<16>(h + g * GSZ + t * ROWS)), split16(aie::broadcast<float, 16>(st[S_R + t])));
    aie::store_v(d + t * ROWS, fma3(split16(v), gain).to_vector<bfloat16>());
  }
}
#endif

#ifdef K_SILR
// exp(-|g|) in fp32 (chain.cc)
static inline v16 exp_neg_abs(v16 g) {
  v16 y = aie::max(fmc(aie::abs(g), -1.4426950408889634f), -126.0f);
  aie::vector<int32, 16> n = aie::to_fixed<int32>(y, 0);
  sp16 t = split16(fmc(aie::sub(y, aie::to_float<float>(n, 0)), 0.6931471805599453f));
  const float c[9] = {1.0f, 1.0f, 1.0f / 2, 1.0f / 6, 1.0f / 24, 1.0f / 120, 1.0f / 720, 1.0f / 5040, 1.0f / 40320};
  v16 p = aie::broadcast<float, 16>(c[8]);
  for (int k = 7; k >= 0; k--) p = aie::add(fms(split16(p), t), c[k]);
  return fm(p, aie::upshift(aie::add(n, 127), 23).cast_to<float>());
}
// silu(gate = acc[g]) * (up = acc[g+1]), bf16 [16 tokens][16] at the start of acc[g]
void silr_c(float *__restrict acc, int32_t g) {
  aie::set_rounding(aie::rounding_mode::conv_even);
  float *s = acc + g * GSZ;
  bfloat16 *d = (bfloat16 *)s;
  for (int t = 0; t < NT; t++) {  // the output (32 B a token) stays behind the input (64 B)
    v16 x = aie::load_v<16>(s + t * ROWS), e = exp_neg_abs(x), q = aie::add(e, 1.0f), r = aie::inv(q);
    for (int k = 0; k < 2; k++) r = fm(r, aie::sub(2.0f, fm(q, r)));
    v16 sg = aie::select(fm(e, r), r, aie::ge(x, 0.0f));
    aie::store_v(d + t * ROWS, fma3(split16(fm(x, sg)), split16(aie::load_v<16>(s + GSZ + t * ROWS))).to_vector<bfloat16>());
  }
}
#endif

#ifdef K_EMX
// object j (of 8) of the bf16 group at acc[g], in the GEMMs' input order: [2 k blocks][4 x 4 tokens], [4][8]
void emx_c(const float *__restrict acc, float *__restrict o, int32_t g, int32_t j) {
  const bfloat16 *__restrict s = (const bfloat16 *)(acc + g * GSZ) + (j & 3) * 4 * ROWS + (j >> 2) * 8;
  for (int t = 0; t < 4; t++) aie::store_v((bfloat16 *)o + t * 8, aie::load_v<8>(s + t * ROWS));
}
#endif

#ifdef K_EMR
// 16 floats of the buffer
void emr_c(const float *__restrict acc, float *__restrict o, int32_t i) { aie::store_v(o, aie::load_v<16>(acc + i * ROWS)); }
#endif
}
