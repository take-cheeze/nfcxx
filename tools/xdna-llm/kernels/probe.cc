#include <aie_api/aie.hpp>
#include <stdint.h>
extern "C" {
// Sum a chunk of int8 into acc[0..15] (int32); touches every byte at vector rate.
void probe_sum(const int8_t *__restrict w, int32_t *__restrict acc, int32_t n) {
  aie::accum<acc32, 32> a;
  a.from_vector(aie::load_v<32>(acc));
  const aie::vector<int8_t, 64> ones = aie::broadcast<int8_t, 64>(1);
  for (int i = 0; i < n; i += 64) chess_prepare_for_pipelining {
    aie::vector<int8_t, 64> v = aie::load_v<64>(w + i);
    a = aie::mac(a, v.extract<32>(0), ones.extract<32>(0));
    a = aie::mac(a, v.extract<32>(1), ones.extract<32>(1));
  }
  aie::store_v(acc, a.to_vector<int32_t>(0));
}
}
