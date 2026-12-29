// The kernel `scale` of native.cu written by hand: the blocks with an even number, and 1 more in each result so that the test
// sees who wrote it. On a Hexagon DSP the sums are made in the vector unit (the worker has one of its contexts then).
#include "nfcxx_kernel.h"
#ifdef __HVX__
#include <hexagon_types.h>
#include <hvx_hexagon_protos.h>
#endif

static int scale_block(const nfc_launch *l, const u32 *block3) {
  if (block3[0] & 1) return 0;   // the compiled kernel does this one
  const f32 k = NFC_LD(f32, NFC_ARG(l, 0));
  const i32 add = NFC_LD(i32, NFC_ARG(l, 0) + 4);
  const i32 *in = (const i32 *)NFC_LDP(NFC_ARG(l, 1));
  i32 *out = (i32 *)NFC_LDP(NFC_ARG(l, 2));
  u32 *sum = (u32 *)NFC_LDP(NFC_ARG(l, 3));
  const u32 n = l->block[0], base = block3[0] * n;
  u32 total = 0;
  for (u32 t = 0; t < n; t++) {
    total += (u32)in[base + t];
    out[base + t] = (i32)(k * (f32)in[base + t]) + add;
  }
#ifdef __HVX__
  for (u32 t = 0; t + 32 <= n; t += 32) {
    HVX_Vector *v = (HVX_Vector *)(out + base + t);   // device memory is aligned for a vector, and a block here is 128 threads
    *v = Q6_Vw_vadd_VwVw(*v, Q6_V_vsplat_R(1));
  }
#else
  for (u32 t = 0; t < n; t++) out[base + t] += 1;
#endif
  sum[block3[0]] = total;
  return 1;
}
NFC_NATIVES({"_Z5scale5ScalePKiPiPj", scale_block});
