// int4 x bf16 GEMM for 8 tokens on XDNA2 (AIE2P), K streamed in 512-wide slices.
// 32-lane bf16 MACs: a weight row's 32 nibbles are unpacked once (u read as bf16 128 + u = 136 + code) and multiplied
// with all 8 tokens' x; one reduction per row and token per chunk.  The host subtracts 136 * sum_k x[k][t] and applies
// the row scales.  (aie::mmul<8,8,4> bf16 is emulated on AIE2P and was ~3x slower.)
#include <aie_api/aie.hpp>
#include <stdint.h>

#define ROWS 16
#define KC 512
#define GSZ (ROWS * 8)  // floats a 16-row group: [16 rows][8 tokens]

extern "C" {

#ifdef K_GEMM8
// 4 tokens of one row: AIE2P has 5 accumulator registers, so 8 tokens at once spill.
__attribute__((always_inline)) static inline aie::vector<float, 16> row4(const uint8_t *__restrict wr,
                                                                       const bfloat16 *__restrict x) {
  aie::accum<accfloat, 32> a0 = aie::zeros<accfloat, 32>(), a1 = a0, a2 = a0, a3 = a0;
  for (int k = 0; k < KC; k += 32) chess_prepare_for_pipelining chess_loop_range(KC / 32, ) {
    aie::vector<uint8, 16> b = aie::load_v<16>(wr + k / 2);
    aie::vector<uint16, 32> u = b.cast_to<uint4>().unpack<uint8>().unpack<uint16>();
    aie::vector<bfloat16, 32> wb = aie::bit_or((uint16)0x4300, u).cast_to<bfloat16>();
    a0 = aie::mac(a0, wb, aie::load_v<32>(x + 0 * KC + k));
    a1 = aie::mac(a1, wb, aie::load_v<32>(x + 1 * KC + k));
    a2 = aie::mac(a2, wb, aie::load_v<32>(x + 2 * KC + k));
    a3 = aie::mac(a3, wb, aie::load_v<32>(x + 3 * KC + k));
  }
  // four 32-lane sums at once: halves -> [a0 16][a1 16], [a2 16][a3 16] -> [a0 8][a1 8][a2 8][a3 8] -> 4 x 4 -> ...
  aie::vector<float, 32> v0 = a0.to_vector<float>(), v1 = a1.to_vector<float>(), v2 = a2.to_vector<float>(),
                         v3 = a3.to_vector<float>();
  aie::vector<float, 32> t01 = aie::add(aie::concat(v0.extract<16>(0), v1.extract<16>(0)),
                                        aie::concat(v0.extract<16>(1), v1.extract<16>(1)));
  aie::vector<float, 32> t23 = aie::add(aie::concat(v2.extract<16>(0), v3.extract<16>(0)),
                                        aie::concat(v2.extract<16>(1), v3.extract<16>(1)));
  aie::vector<float, 32> t = aie::add(aie::concat(t01.extract<8>(0), t01.extract<8>(2), t23.extract<8>(0), t23.extract<8>(2)),
                                      aie::concat(t01.extract<8>(1), t01.extract<8>(3), t23.extract<8>(1), t23.extract<8>(3)));
  // t: 4 groups of 8; fold each group: unzip pairs of lanes three times
  aie::vector<float, 16> e, f;
  {
    auto [p, q] = aie::interleave_unzip(t.extract<16>(0), t.extract<16>(1), 1);  // even / odd lanes
    e = aie::add(p, q);                                                         // [a0 4][a1 4][a2 4][a3 4]
  }
  {
    auto [p, q] = aie::interleave_unzip(e, e, 1);
    f = aie::add(p, q);  // lanes 0..7: [a0 2][a1 2][a2 2][a3 2]
  }
  auto [p, q] = aie::interleave_unzip(f, f, 1);
  return aie::add(p, q);  // lanes 0..3: a0..a3
}

// w: [16 rows][KC/2] (row-major nibbles, low first); x: [8 tokens][KC] bf16 (as uint16); acc[g*GSZ + row*8 + t]
void gemm8_c(const uint8_t *__restrict w, const uint16_t *__restrict x_, float *__restrict acc, int32_t kc, int32_t g) {
  const bfloat16 *__restrict x = (const bfloat16 *)x_;
  float *__restrict o = acc + g * GSZ;
  for (int r = 0; r < ROWS; r++) {
    aie::vector<float, 16> lo = row4(w + r * (KC / 2), x), hi = row4(w + r * (KC / 2), x + 4 * KC);
    aie::vector<float, 8> s = aie::concat(lo.extract<4>(0), hi.extract<4>(0));
    if (kc) s = aie::add(s, aie::load_v<8>(o + r * 8));
    aie::store_v(o + r * 8, s);
  }
}
#endif

#ifdef K_CFG8
void cfg8_c(const uint16_t *__restrict p, int32_t *__restrict cfg) {
  const int32_t *q = (const int32_t *)p;
  for (int i = 0; i < 8; i++) cfg[i] = q[i];
}
#endif

#ifdef K_EMIT8
void emit8_c(const float *__restrict acc, float *__restrict o, int32_t g) {
  const float *s = acc + g * GSZ;
  for (int i = 0; i < GSZ; i += 16) aie::store_v(o + i, aie::load_v<16>(s + i));
}
#endif

}
