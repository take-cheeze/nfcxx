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

// aie::invsqrt is an approximation; two Newton steps (vector fp32 ops) make it fp32-accurate.
static inline float rsqrt_mean(float ss) {
  aie::vector<float, 16> a = aie::add(aie::mul(aie::broadcast<float, 16>(ss), 1.0f / HID).to_vector<float>(), EPS);
  aie::vector<float, 16> y = aie::invsqrt(a);
  for (int k = 0; k < 2; k++) {  // y = y (1.5 - 0.5 a y^2)
    aie::vector<float, 16> ay2 = aie::mul(aie::mul(a, y).to_vector<float>(), y).to_vector<float>();
    y = aie::mul(y, aie::sub(1.5f, aie::mul(ay2, 0.5f).to_vector<float>())).to_vector<float>();
  }
  return y[0];
}

static inline float sum16(aie::accum<accfloat, 16> a) { return aie::reduce_add(a.to_vector<float>()); }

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
// exp(-|g|) in fp32: 2^y with y = -|g| log2(e) = n + f, 2^f from a degree-8 Taylor polynomial (|f| < 1, ~1e-7),
// 2^n built in the exponent bits.  (aie::tanh / aie::exp2 return bf16: the SwiGLU was off by ~0.5% an element.)
static inline aie::vector<float, 16> exp_neg_abs(aie::vector<float, 16> g) {
  aie::vector<float, 16> y = aie::mul(aie::abs(g), -1.4426950408889634f).to_vector<float>();
  y = aie::max(y, -126.0f);
  aie::vector<int32, 16> n = aie::to_fixed<int32>(y, 0);
  aie::vector<float, 16> f = aie::sub(y, aie::to_float<float>(n, 0));
  aie::vector<float, 16> t = aie::mul(f, 0.6931471805599453f).to_vector<float>();
  const float c[9] = {1.0f, 1.0f, 1.0f / 2, 1.0f / 6, 1.0f / 24, 1.0f / 120, 1.0f / 720, 1.0f / 5040, 1.0f / 40320};
  aie::vector<float, 16> p = aie::broadcast<float, 16>(c[8]);
  for (int k = 7; k >= 0; k--) p = aie::add(aie::mul(p, t).to_vector<float>(), c[k]);
  aie::vector<int32, 16> e = aie::upshift(aie::add(n, 127), 23);
  return aie::mul(p, e.cast_to<float>()).to_vector<float>();
}

// up[r] = silu(gate[r]) * up[r]
void silu_c(const float *__restrict gate, float *__restrict up) {
  aie::vector<float, 16> g = aie::load_v<16>(gate);
  aie::vector<float, 16> u = aie::load_v<16>(up);
  aie::vector<float, 16> e = exp_neg_abs(g);
  aie::vector<float, 16> d = aie::add(e, 1.0f);
  aie::vector<float, 16> r = aie::inv(d);
  for (int k = 0; k < 2; k++)  // Newton: r = r (2 - d r)
    r = aie::mul(r, aie::sub(2.0f, aie::mul(d, r).to_vector<float>())).to_vector<float>();
  // sigmoid(g) = 1 / (1 + e^-g) for g >= 0, e^g / (1 + e^g) otherwise
  aie::vector<float, 16> sn = aie::mul(e, r).to_vector<float>();
  aie::vector<float, 16> sg = aie::select(sn, r, aie::ge(g, 0.0f));
  aie::vector<float, 16> gs = aie::mul(g, sg).to_vector<float>();
  aie::store_v(up, aie::mul(gs, u).to_vector<float>());
}
#endif

#ifdef K_CFG
void cfg_c(const float *__restrict p, int32_t *__restrict cfg) {
  const int32_t *q = (const int32_t *)p;
  for (int i = 0; i < 8; i++) cfg[i] = q[i];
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
  aie::accum<accfloat, 16> a = aie::zeros<accfloat, 16>();
  for (int i = 0; i < PIECE; i += 16) chess_prepare_for_pipelining {
    aie::accum<accfloat, 16> v;
    v.from_vector(aie::load_v<16>(p + i));
    aie::vector<bfloat16, 16> b = v.to_vector<bfloat16>();
    aie::store_v(d + i, b);
    a = aie::add(a, b);
  }
  float t = sum16(a);
  st[S_SX] = idx ? st[S_SX] + t : t;
}
#endif

#ifdef K_SS
void ss_c(const float *__restrict p, float *__restrict st, int32_t idx) {
  aie::accum<accfloat, 16> a = aie::zeros<accfloat, 16>();
  for (int i = 0; i < PIECE; i += 16) chess_prepare_for_pipelining {
    aie::vector<float, 16> v = aie::load_v<16>(p + i);
    a = aie::mac(a, v, v);
  }
  float t = sum16(a);
  st[S_SS] = idx ? st[S_SS] + t : t;
}
#endif

#ifdef K_RES
// h1 = h + o * rms(o)^-1 * g (g already holds offset + weight); sums h1^2
void res_c(const float *__restrict po, const float *__restrict ph, const float *__restrict pg, float *__restrict h1,
           float *__restrict st, int32_t idx) {
  if (idx == 0) {
    st[S_R] = rsqrt_mean(st[S_SS]);
    st[S_SS2] = 0.0f;
  }
  float r = st[S_R];
  float *d = h1 + idx * PIECE;
  aie::accum<accfloat, 16> a = aie::zeros<accfloat, 16>();
  for (int i = 0; i < PIECE; i += 16) chess_prepare_for_pipelining {
    aie::vector<float, 16> o = aie::load_v<16>(po + i);
    aie::vector<float, 16> g = aie::load_v<16>(pg + i);
    aie::vector<float, 16> og = aie::mul(aie::mul(o, r).to_vector<float>(), g).to_vector<float>();
    aie::vector<float, 16> h = aie::add(og, aie::load_v<16>(ph + i));
    aie::store_v(d + i, h);
    a = aie::mac(a, h, h);
  }
  st[S_SS2] += sum16(a);
}
#endif

#ifdef K_LDH
// h1 = h (the first launch: the embedding row); sums h1^2
void ldh_c(const float *__restrict ph, float *__restrict h1, float *__restrict st, int32_t idx) {
  float *d = h1 + idx * PIECE;
  aie::accum<accfloat, 16> a = aie::zeros<accfloat, 16>();
  for (int i = 0; i < PIECE; i += 16) chess_prepare_for_pipelining {
    aie::vector<float, 16> h = aie::load_v<16>(ph + i);
    aie::store_v(d + i, h);
    a = aie::mac(a, h, h);
  }
  float t = sum16(a);
  st[S_SS2] = idx ? st[S_SS2] + t : t;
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
  float r = st[S_R2];
  const float *s = h1 + idx * PIECE;
  bfloat16 *d = (bfloat16 *)xin + idx * PIECE;
  aie::accum<accfloat, 16> a = aie::zeros<accfloat, 16>();
  for (int i = 0; i < PIECE; i += 16) chess_prepare_for_pipelining {
    aie::vector<float, 16> h = aie::load_v<16>(s + i);
    aie::vector<float, 16> g = aie::load_v<16>(pg + i);
    aie::accum<accfloat, 16> x = aie::mul(aie::mul(h, r).to_vector<float>(), g);
    aie::vector<bfloat16, 16> b = x.to_vector<bfloat16>();
    aie::store_v(d + i, b);
    a = aie::add(a, b);
  }
  st[S_SX] += sum16(a);
}
#endif

#ifdef K_EMIT
void emit_c(const float *__restrict h1, float *__restrict o, int32_t base) {
  aie::store_v(o, aie::load_v<16>(h1 + base));
}
#endif

}
