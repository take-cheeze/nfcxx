// The operations of lib/cuda/cpu/native/lanes.h on the lanes of one block: lanes_kernel.c runs this on the device (with the vector
// unit on a Hexagon DSP), lanes_expect.c on the host with lanes.h's plain loops, and lanes.cu compares what they give.
#include "native/lanes.h"
enum { LANES_H = 25, LANES_F = 7 };   // results of halves and of floats, NL of each
static void lanes_ops(const u16 *a, const u16 *b, const u16 *c, const u32 *w, u16 *out, f32 *fout, const nl_ex2_t *ex2,
                      const nl_rcp_t *rcp) {
  const hv x = hv_load(a), y = hv_load(b), z = hv_load(c);
  const hv m = hv_gt(x, y), n = hv_eq16(hv_and(x, hv_splat(3)), hv_zero());
  int k = 0;
#define OUT(e) hv_store(out + NL * k++, (e))
  OUT(hv_splat((u16)w[0]));
  OUT(hv_quads(w));
  OUT(hv_and(x, y)); OUT(hv_or(x, y)); OUT(hv_andn(x, y)); OUT(hv_not(x));
  OUT(m); OUT(n);
  OUT(hv_mux(m, x, y)); OUT(hv_mux(n, y, z));
  OUT(hv_splat((u16)(hv_any(n) + 2 * hv_any(hv_and(m, hv_not(m))) + 4 * hv_any(hv_and(n, hv_splat(0x100))))));
  OUT(hv_neg(x));
  OUT(hv_add16(x, y));
  OUT(hv_sub(x, y));
  OUT(hv_fma(x, y, z));
  OUT(hv_mul(x, y));
  OUT(hv_of(fv_add(fv_of(x), fv_of(y))));
  OUT(hv_and(hv_ex2(z, n, ex2), n));
  OUT(hv_and(hv_ex2(hv_or(x, hv_splat(0x8000)), hv_not(n), ex2), hv_not(n)));
  f32 f[NL] NL_ALIGN;
  u16 h[NL];
  fv_store(f, fv_mulh(x, z));
  nl_f2h(h, f, NL);
  OUT(hv_load(h));
  OUT(hv_of(fv_load(f)));
  OUT(hv_rcp(x, rcp));
  OUT(hv_rcp(hv_add16(hv_and(x, hv_splat(0x1fff)), hv_splat(NL_RCP_LO)), rcp));   // from the table
  hv acc = hv_zero();   // a chain, as a kernel has them
  fv sum = fv_zero();
  for (int i = 0; i < 4; i++) { acc = hv_mux(i & 1 ? m : n, hv_fma(x, hv_splat((u16)(0x3000 + 0x111 * i)), acc), acc); sum = fv_add(sum, fv_of(acc)); }
  OUT(acc);
  OUT(hv_of(sum));
#undef OUT
  fv_store(fout, fv_of(x));
  fv_store(fout + NL, fv_mulh(x, y));
  fv_store(fout + 2 * NL, fv_add(fv_mulh(x, y), fv_of(z)));
  // quarters of the lanes
  const fv p = fv_mulh(x, y), fz = fv_of(z);
  f32 small[32];
  for (int i = 0; i < 32; i++) small[i] = (f32)((i & 3) * (i & 3)) - (f32)(i >> 3);
  const qv wq = qv_load(small);
  for (int q = 0; q < 4; q++) {
    const qv a = fv_quarter(p, q), b = fv_quarter(fz, q);
    qv_store(fout + 3 * NL + 32 * q, a);
    qv_store(fout + 4 * NL + 32 * q, qv_half(qv_add(a, b)));
    qv_store(fout + 5 * NL + 32 * q, qv_rot(a, q == 0 ? 1 : q == 1 ? 3 : q == 2 ? 16 : 31));
    qv_store(fout + 6 * NL + 32 * q, qv_add(qv_mul(b, wq), qv_rot(b, 16)));   // a product by a small number is exact
  }
}
