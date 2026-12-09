// int4 x bf16 GEMV slice for XDNA2 (AIE2P).  Weights are unsigned nibbles u = code + 8; with bf16 bits
// 0x4300 | u the weight reads as 128 + u = 136 + code, so the host subtracts 136 * sum(x) per output.
// fp32 accumulation keeps that fold exact to ~1e-6 relative.
#include <aie_api/aie.hpp>
#include <stdint.h>

#ifndef ROWS
#define ROWS 16
#endif
#ifndef KC
#define KC 512
#endif
#define XHDR 16  // int32 header words in front of x

extern "C" {

// w: ROWS rows x KC nibbles (row-major, low nibble first); xobj: header + x bf16;
// out[g*ROWS + r] (+)= w_r . x[kc*KC ...]; kc == 0 overwrites.
void gemv_i4(const uint8_t *__restrict w, const int32_t *__restrict xobj, float *__restrict out, int32_t kc,
             int32_t g) {
  const bfloat16 *__restrict x = (const bfloat16 *)(xobj + XHDR) + kc * KC;
  float *__restrict o = out + g * ROWS;
  for (int r = 0; r < ROWS; r++) {
    const uint8_t *__restrict wr = w + r * (KC / 2);
    aie::accum<accfloat, 32> acc = aie::zeros<accfloat, 32>();
    for (int k = 0; k < KC; k += 64) chess_prepare_for_pipelining chess_loop_range(KC / 64, ) {
      aie::vector<uint8, 32> b = aie::load_v<32>(wr + k / 2);
      aie::vector<uint16, 64> u = b.cast_to<uint4>().unpack<uint8>().unpack<uint16>();
      aie::vector<bfloat16, 64> wb = aie::bit_or((uint16)0x4300, u).cast_to<bfloat16>();
      aie::vector<bfloat16, 64> xv = aie::load_v<64>(x + k);
      acc = aie::mac(acc, wb.extract<32>(0), xv.extract<32>(0));
      acc = aie::mac(acc, wb.extract<32>(1), xv.extract<32>(1));
    }
    float s = aie::reduce_add(acc.to_vector<float>());
    o[r] = kc ? o[r] + s : s;
  }
}

}
