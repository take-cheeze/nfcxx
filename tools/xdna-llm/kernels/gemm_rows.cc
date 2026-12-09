// int4 x bf16 GEMM for NT tokens (a multiple of 4) on XDNA2 (AIE2P), K streamed in 512-wide slices.
// Vector lanes are 16 rows x 2 k: a chunk is [k2 = 256][16 rows][2 k] nibbles (low first), x a slice
// [k2][token] of bf16 pairs.  One unpacked weight vector (u read as bf16 is 128 + u = 136 + code) feeds 4 MACs, one a
// token, against that token's x pair broadcast over 16 lanes; the 2 k phases are folded once a slice, so there is no
// per-row reduction.  The host subtracts 136 * sum_k x[k][t] and applies the row scales.
// (A row's 32 nibbles x 4 tokens' x with a shuffle-tree reduction per row and slice was ~1.4x slower, and
// aie::mmul<4,8,4> / <8,8,4> bf16 are emulated with broadcast MACs on AIE2P: ~2x slower.)
#include <aie_api/aie.hpp>
#include <stdint.h>

#define ROWS 16
#define KC 512
#ifndef NT
#define NT 8
#endif
#define GSZ (ROWS * NT)  // floats a 16-row group: [token][16 rows]

extern "C" {

#ifdef K_GEMM
static inline aie::vector<float, 16> fold2(aie::accum<accfloat, 32> a) {  // lanes r*2+kk -> 16 rows
  aie::vector<float, 32> v = a.to_vector<float>();
  auto [p, q] = aie::interleave_unzip(v.extract<16>(0), v.extract<16>(1), 1);
  return aie::add(p, q);
}

// acc[g*GSZ + t*16 + row] (+)= w_row . x_t over this slice
void gemm_c(const uint8_t *__restrict w, const uint16_t *__restrict x_, float *__restrict acc, int32_t kc, int32_t g) {
  const uint32_t *__restrict x = (const uint32_t *)x_;
  float *__restrict o = acc + g * GSZ;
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

#ifdef K_CFG
void cfg_c(const uint16_t *__restrict p, int32_t *__restrict cfg) {
  const int32_t *q = (const int32_t *)p;
  for (int i = 0; i < 8; i++) cfg[i] = q[i];
}
#endif

#ifdef K_EMIT
void emit_c(const float *__restrict acc, float *__restrict o, int32_t g) {
  const float *s = acc + g * GSZ;
  for (int i = 0; i < GSZ; i += 16) aie::store_v(o + i, aie::load_v<16>(s + i));
}
#endif

}
