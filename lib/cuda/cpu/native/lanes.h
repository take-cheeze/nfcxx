// lanes.h: the threads of a block as lanes of vectors, for kernels written by hand (NFCXX_CUDA_NATIVE, docs/notes/cuda-cpu.md).
// A value of each of 128 threads is an `hv` when it is a half (__half, as its bits) or a mask, and an `fv` when it is a float.
// On a Hexagon DSP an hv is two vectors of the vector unit (HVX) and an fv four; elsewhere they are arrays, with loops.
//
// The operations round as the compiled kernel's do (nfcxx_kernel.h): a product of two halves is exact as a float, a sum of floats is
// rounded to a float and then to a half. The DSP's vector unit does the same (its IEEE operations on halves and floats; measured on
// a V68 against nfcxx_kernel.h: no difference), so a kernel written with these gives the bits of the compiled one.
//
// A mask has all bits of a lane set or none. The place of a thread among the lanes is the kernel's choice. A quarter of the lanes
// as 32 floats is a `qv`, for sums across the lanes.
#ifndef NFCXX_NATIVE_LANES_H
#define NFCXX_NATIVE_LANES_H
#include "../nfcxx_kernel.h"
#define NL 128

// 2^x of a half x, as the compiled kernel has it (ex2.approx.f16x2)
NFC_INLINE u16 nl_ex2(u16 x) { return (u16)nfc_ex2_h2(x); }
// The halves from -0 down to -8 are 0x8000 to 0xc800: a table of 2^x for them, which hv_ex2 reads. The DSP's vector unit gathers
// from VTCM into VTCM only, so the table and a place for each thread's gathers are in the memory that a kernel gets for a launch:
// the kernel asks for NL_EX2_BYTES (nfc_native's vtcm), fills the table in begin() (nl_ex2_fill) and gets its own part in a block
// (nl_ex2_of; 0 when the launch has more threads than there are places).
#define NL_EX2_N 0x4801
#define NL_EX2_TABLE ((2 * NL_EX2_N + 127) & ~127)
#define NL_EX2_WORKERS 32
#define NL_EX2_BYTES (NL_EX2_TABLE + 256 * NL_EX2_WORKERS)
typedef struct { const u16 *table; u16 *slot; } nl_ex2_t;
NFC_INLINE void nl_ex2_fill(const nfc_launch *l) {
  static u16 made[NL_EX2_N];
  static int ready;
  if (!ready) { for (u32 i = 0; i < NL_EX2_N; i++) made[i] = nl_ex2((u16)(0x8000u | i)); ready = 1; }
  __builtin_memcpy(l->vtcm, made, sizeof made);
}
NFC_INLINE int nl_ex2_of(nl_ex2_t *e, const nfc_launch *l) {
  if (!l->vtcm || l->worker >= NL_EX2_WORKERS) return 0;
  e->table = (const u16 *)l->vtcm;
  e->slot = (u16 *)(l->vtcm + NL_EX2_TABLE + 256 * l->worker);
  return 1;
}

// 1 / x of a half x, as the compiled kernel has it (a float's division, then the nearest half)
NFC_INLINE u16 nl_rcp(u16 x) { return nfc_f2h_rn(0, 1.0f / nfc_h2f(0, x)); }
// A second table, of 1 / x for the halves from 2^-9 to 1 (0x1800 to 0x3c00), which hv_rcp reads: what 1 - a is for an opacity a.
// A kernel that uses both tables asks for NL_TABLES_BYTES, fills them in begin() (nl_tables_fill) and gets its part in a block
// (nl_tables_of). The two tables and the places of the threads' gathers are within 64 KB.
#define NL_RCP_LO 0x1800
#define NL_RCP_N 0x2401
#define NL_RCP_TABLE ((2 * NL_RCP_N + 127) & ~127)
#define NL_TABLES_WORKERS 32
#define NL_TABLES_BYTES (NL_EX2_TABLE + NL_RCP_TABLE + 256 * NL_TABLES_WORKERS)
typedef struct { const u16 *table; u16 *slot; } nl_rcp_t;
NFC_INLINE void nl_tables_fill(const nfc_launch *l) {
  static u16 made[NL_RCP_N];
  static int ready;
  if (!ready) { for (u32 i = 0; i < NL_RCP_N; i++) made[i] = nl_rcp((u16)(NL_RCP_LO + i)); ready = 1; }
  nl_ex2_fill(l);
  __builtin_memcpy(l->vtcm + NL_EX2_TABLE, made, sizeof made);
}
NFC_INLINE int nl_tables_of(nl_ex2_t *e, nl_rcp_t *r, const nfc_launch *l) {
  if (!l->vtcm || l->worker >= NL_TABLES_WORKERS) return 0;
  e->table = (const u16 *)l->vtcm;
  r->table = (const u16 *)(l->vtcm + NL_EX2_TABLE);
  e->slot = r->slot = (u16 *)(l->vtcm + NL_EX2_TABLE + NL_RCP_TABLE + 256 * l->worker);
  return 1;
}

#ifdef __HVX__
#include <hexagon_types.h>
#include <hvx_hexagon_protos.h>
#define NL_ALIGN __attribute__((aligned(128)))
typedef struct { HVX_Vector v[2]; } hv;
typedef struct { HVX_Vector v[4]; } fv;   // v[2k] has the even lanes of the half vector k, v[2k + 1] the odd ones
#define NL2(e) ((hv){{(e(0)), (e(1))}})
NFC_INLINE hv hv_splat(u16 x) { const HVX_Vector s = Q6_Vh_vsplat_R(x); return (hv){{s, s}}; }
NFC_INLINE hv hv_zero(void) { const HVX_Vector s = Q6_V_vzero(); return (hv){{s, s}}; }
NFC_INLINE hv hv_load(const u16 *p) { return (hv){{*(const HVX_UVector *)p, *(const HVX_UVector *)(p + 64)}}; }
NFC_INLINE void hv_store(u16 *p, hv a) { *(HVX_UVector *)p = a.v[0]; *(HVX_UVector *)(p + 64) = a.v[1]; }
// lane l of vector k gets the half (l & 3) of rows[k]: w[2k] has halves 0 and 1, w[2k + 1] halves 2 and 3
NFC_INLINE hv hv_quads(const u32 *w) {
#define E(k) Q6_V_lo_W(Q6_W_vshuff_VVR(Q6_V_vsplat_R((i32)w[2 * k + 1]), Q6_V_vsplat_R((i32)w[2 * k]), -4))
  return NL2(E);
#undef E
}
NFC_INLINE hv hv_and(hv a, hv b) { return (hv){{Q6_V_vand_VV(a.v[0], b.v[0]), Q6_V_vand_VV(a.v[1], b.v[1])}}; }
NFC_INLINE hv hv_or(hv a, hv b) { return (hv){{Q6_V_vor_VV(a.v[0], b.v[0]), Q6_V_vor_VV(a.v[1], b.v[1])}}; }
NFC_INLINE hv hv_andn(hv a, hv b) { return (hv){{Q6_V_vand_VV(a.v[0], Q6_V_vnot_V(b.v[0])), Q6_V_vand_VV(a.v[1], Q6_V_vnot_V(b.v[1]))}}; }   // a & ~b
NFC_INLINE hv hv_not(hv a) { return (hv){{Q6_V_vnot_V(a.v[0]), Q6_V_vnot_V(a.v[1])}}; }
NFC_INLINE hv hv_mux(hv m, hv a, hv b) {
#define E(k) Q6_V_vmux_QVV(Q6_Q_vand_VR(m.v[k], -1), a.v[k], b.v[k])
  return NL2(E);
#undef E
}
NFC_INLINE int hv_any(hv m) {
  return Q6_R_vextract_VR(Q6_Vw_prefixsum_Q(Q6_Q_vand_VR(Q6_V_vor_VV(m.v[0], m.v[1]), -1)), 124) != 0;
}
NFC_INLINE hv hv_neg(hv a) { const HVX_Vector s = Q6_Vh_vsplat_R(0x8000); return (hv){{Q6_V_vxor_VV(a.v[0], s), Q6_V_vxor_VV(a.v[1], s)}}; }
NFC_INLINE hv hv_gt(hv a, hv b) {   // a > b as halves
#define E(k) Q6_V_vand_QR(Q6_Q_vcmp_gt_VhfVhf(a.v[k], b.v[k]), -1)
  return NL2(E);
#undef E
}
NFC_INLINE hv hv_eq16(hv a, hv b) {   // the same bits
#define E(k) Q6_V_vand_QR(Q6_Q_vcmp_eq_VhVh(a.v[k], b.v[k]), -1)
  return NL2(E);
#undef E
}
NFC_INLINE hv hv_add16(hv a, hv b) { return (hv){{Q6_Vh_vadd_VhVh(a.v[0], b.v[0]), Q6_Vh_vadd_VhVh(a.v[1], b.v[1])}}; }   // as integers
NFC_INLINE hv hv_sub(hv a, hv b) { return (hv){{Q6_Vhf_vsub_VhfVhf(a.v[0], b.v[0]), Q6_Vhf_vsub_VhfVhf(a.v[1], b.v[1])}}; }
NFC_INLINE fv fv_of(hv a) {
  const HVX_VectorPair p = Q6_Wsf_vcvt_Vhf(a.v[0]), q = Q6_Wsf_vcvt_Vhf(a.v[1]);
  return (fv){{Q6_V_lo_W(p), Q6_V_hi_W(p), Q6_V_lo_W(q), Q6_V_hi_W(q)}};
}
NFC_INLINE fv fv_mulh(hv a, hv b) {   // the products of halves, which are exact
  const HVX_VectorPair p = Q6_Wsf_vmpy_VhfVhf(a.v[0], b.v[0]), q = Q6_Wsf_vmpy_VhfVhf(a.v[1], b.v[1]);
  return (fv){{Q6_V_lo_W(p), Q6_V_hi_W(p), Q6_V_lo_W(q), Q6_V_hi_W(q)}};
}
NFC_INLINE fv fv_add(fv a, fv b) {
  return (fv){{Q6_Vsf_vadd_VsfVsf(a.v[0], b.v[0]), Q6_Vsf_vadd_VsfVsf(a.v[1], b.v[1]), Q6_Vsf_vadd_VsfVsf(a.v[2], b.v[2]), Q6_Vsf_vadd_VsfVsf(a.v[3], b.v[3])}};
}
NFC_INLINE fv fv_zero(void) { const HVX_Vector s = Q6_V_vzero(); return (fv){{s, s, s, s}}; }
NFC_INLINE hv hv_of(fv a) { return (hv){{Q6_Vhf_vcvt_VsfVsf(a.v[0], a.v[1]), Q6_Vhf_vcvt_VsfVsf(a.v[2], a.v[3])}}; }   // to the nearest half
NFC_INLINE void fv_store(f32 *p, fv a) {   // in the order of the lanes
  const HVX_VectorPair x = Q6_W_vshuff_VVR(a.v[1], a.v[0], -4), y = Q6_W_vshuff_VVR(a.v[3], a.v[2], -4);
  HVX_UVector *o = (HVX_UVector *)p;
  o[0] = Q6_V_lo_W(x); o[1] = Q6_V_hi_W(x); o[2] = Q6_V_lo_W(y); o[3] = Q6_V_hi_W(y);
}
// 2^x where `use` is set: from the table (nl_ex2_fill), and one by one for an x outside of it
static __attribute__((noinline)) hv hv_ex2_slow(hv x, hv r, hv bad) {
  u16 xa[NL] NL_ALIGN, ra[NL] NL_ALIGN, ba[NL] NL_ALIGN;
  hv_store(xa, x); hv_store(ra, r); hv_store(ba, bad);
  for (int i = 0; i < NL; i++) if (ba[i]) ra[i] = nl_ex2(xa[i]);
  return hv_load(ra);
}
NFC_INLINE hv hv_ex2(hv x, hv use, const nl_ex2_t *e) {
  const HVX_Vector sign = Q6_Vh_vsplat_R(0x8000), top = Q6_Vh_vsplat_R(NL_EX2_N - 1);
  hv bad;
  for (int k = 0; k < 2; k++) {
    const HVX_Vector t = Q6_V_vxor_VV(x.v[k], sign);   // the table's index for a half from -0 to -8; above it for any other
    bad.v[k] = Q6_V_vand_VV(Q6_V_vand_QR(Q6_Q_vcmp_gt_VuhVuh(t, top), -1), use.v[k]);
    Q6_vgather_ARMVh((HVX_Vector *)(e->slot + 64 * k), (int)(uintptr_t)e->table, 2 * NL_EX2_N - 1, Q6_Vh_vasl_VhR(t, 1));
  }
  const hv r = {{*(const HVX_Vector *)e->slot, *(const HVX_Vector *)(e->slot + 64)}};
  return hv_any(bad) ? hv_ex2_slow(x, r, bad) : r;
}
// floats to halves, to the nearest: n of them, a multiple of 32
NFC_INLINE void nl_f2h(u16 *out, const f32 *in, int n) {
  for (int i = 0; i < n; i += 32) {
    u16 t[64] NL_ALIGN;
    *(HVX_Vector *)t = Q6_Vhf_vcvt_VsfVsf(*(const HVX_UVector *)(in + i), Q6_V_vzero());
    for (int j = 0; j < 32; j++) out[i + j] = t[2 * j];
  }
}
// 1 / x: from the table (nl_tables_fill), and one by one for an x outside of it
static __attribute__((noinline)) hv hv_rcp_slow(hv x, hv r, hv bad) {
  u16 xa[NL] NL_ALIGN, ra[NL] NL_ALIGN, ba[NL] NL_ALIGN;
  hv_store(xa, x); hv_store(ra, r); hv_store(ba, bad);
  for (int i = 0; i < NL; i++) if (ba[i]) ra[i] = nl_rcp(xa[i]);
  return hv_load(ra);
}
NFC_INLINE hv hv_rcp(hv x, const nl_rcp_t *e) {
  const HVX_Vector lo = Q6_Vh_vsplat_R(NL_RCP_LO), top = Q6_Vh_vsplat_R(NL_RCP_N - 1);
  hv bad;
  for (int k = 0; k < 2; k++) {
    const HVX_Vector t = Q6_Vh_vsub_VhVh(x.v[k], lo);   // the table's index; above it for a half that is not in the table
    bad.v[k] = Q6_V_vand_QR(Q6_Q_vcmp_gt_VuhVuh(t, top), -1);
    Q6_vgather_ARMVh((HVX_Vector *)(e->slot + 64 * k), (int)(uintptr_t)e->table, 2 * NL_RCP_N - 1, Q6_Vh_vasl_VhR(t, 1));
  }
  const hv r = {{*(const HVX_Vector *)e->slot, *(const HVX_Vector *)(e->slot + 64)}};
  return hv_any(bad) ? hv_rcp_slow(x, r, bad) : r;
}
NFC_INLINE fv fv_load(const f32 *p) {   // in the order of the lanes
  const HVX_UVector *i = (const HVX_UVector *)p;
  const HVX_VectorPair x = Q6_W_vdeal_VVR(i[1], i[0], -4), y = Q6_W_vdeal_VVR(i[3], i[2], -4);
  return (fv){{Q6_V_lo_W(x), Q6_V_hi_W(x), Q6_V_lo_W(y), Q6_V_hi_W(y)}};
}
// A quarter of the lanes as 32 floats: quarter q has the lanes 64 * (q >> 1) + 2 * j + (q & 1), j from 0 to 31.
typedef struct { HVX_Vector v; } qv;
NFC_INLINE qv fv_quarter(fv a, int q) { return (qv){a.v[q]}; }
NFC_INLINE qv qv_load(const f32 *p) { return (qv){*(const HVX_UVector *)p}; }
NFC_INLINE void qv_store(f32 *p, qv a) { *(HVX_UVector *)p = a.v; }
NFC_INLINE qv qv_add(qv a, qv b) { return (qv){Q6_Vsf_vadd_VsfVsf(a.v, b.v)}; }
NFC_INLINE qv qv_mul(qv a, qv b) { return (qv){Q6_Vsf_vmpy_VsfVsf(a.v, b.v)}; }
NFC_INLINE qv qv_half(qv a) { return (qv){Q6_V_lo_W(Q6_Wsf_vcvt_Vhf(Q6_Vhf_vcvt_VsfVsf(a.v, a.v)))}; }   // the nearest half, as a float
NFC_INLINE qv qv_rot(qv a, int k) { return (qv){Q6_V_vror_VR(a.v, 4 * k)}; }   // float j is a's float (j + k) % 32
#else
#define NL_ALIGN
typedef struct { u16 v[NL]; } hv;
typedef struct { f32 v[NL]; } fv;
#define NL_EACH for (int i = 0; i < NL; i++)
NFC_INLINE hv hv_splat(u16 x) { hv r; NL_EACH r.v[i] = x; return r; }
NFC_INLINE hv hv_zero(void) { return hv_splat(0); }
NFC_INLINE hv hv_load(const u16 *p) { hv r; NL_EACH r.v[i] = p[i]; return r; }
NFC_INLINE void hv_store(u16 *p, hv a) { NL_EACH p[i] = a.v[i]; }
NFC_INLINE hv hv_quads(const u32 *w) { hv r; NL_EACH r.v[i] = (u16)(w[2 * (i / 64) + ((i & 3) >> 1)] >> (16 * (i & 1))); return r; }
NFC_INLINE hv hv_and(hv a, hv b) { hv r; NL_EACH r.v[i] = a.v[i] & b.v[i]; return r; }
NFC_INLINE hv hv_or(hv a, hv b) { hv r; NL_EACH r.v[i] = a.v[i] | b.v[i]; return r; }
NFC_INLINE hv hv_andn(hv a, hv b) { hv r; NL_EACH r.v[i] = a.v[i] & (u16)~b.v[i]; return r; }
NFC_INLINE hv hv_not(hv a) { hv r; NL_EACH r.v[i] = (u16)~a.v[i]; return r; }
NFC_INLINE hv hv_mux(hv m, hv a, hv b) { hv r; NL_EACH r.v[i] = m.v[i] ? a.v[i] : b.v[i]; return r; }
NFC_INLINE int hv_any(hv m) { NL_EACH if (m.v[i]) return 1; return 0; }
NFC_INLINE hv hv_neg(hv a) { hv r; NL_EACH r.v[i] = a.v[i] ^ 0x8000u; return r; }
NFC_INLINE hv hv_gt(hv a, hv b) { hv r; NL_EACH r.v[i] = nfc_hgt(0, a.v[i], b.v[i]) ? 0xffffu : 0u; return r; }
NFC_INLINE hv hv_eq16(hv a, hv b) { hv r; NL_EACH r.v[i] = a.v[i] == b.v[i] ? 0xffffu : 0u; return r; }
NFC_INLINE hv hv_add16(hv a, hv b) { hv r; NL_EACH r.v[i] = (u16)(a.v[i] + b.v[i]); return r; }
NFC_INLINE hv hv_sub(hv a, hv b) { hv r; NL_EACH r.v[i] = nfc_hsub(0, a.v[i], b.v[i]); return r; }
NFC_INLINE fv fv_of(hv a) { fv r; NL_EACH r.v[i] = nfc_h2f(0, a.v[i]); return r; }
NFC_INLINE fv fv_mulh(hv a, hv b) { fv r; NL_EACH r.v[i] = nfc_h2f(0, a.v[i]) * nfc_h2f(0, b.v[i]); return r; }
NFC_INLINE fv fv_add(fv a, fv b) { fv r; NL_EACH r.v[i] = a.v[i] + b.v[i]; return r; }
NFC_INLINE fv fv_zero(void) { fv r; NL_EACH r.v[i] = 0.0f; return r; }
NFC_INLINE hv hv_of(fv a) { hv r; NL_EACH r.v[i] = nfc_f2h_rn(0, a.v[i]); return r; }
NFC_INLINE void fv_store(f32 *p, fv a) { NL_EACH p[i] = a.v[i]; }
NFC_INLINE hv hv_ex2(hv x, hv use, const nl_ex2_t *e) { (void)e; hv r; NL_EACH r.v[i] = use.v[i] ? nl_ex2(x.v[i]) : 0; return r; }
NFC_INLINE void nl_f2h(u16 *out, const f32 *in, int n) { for (int i = 0; i < n; i++) out[i] = nfc_f2h_rn(0, in[i]); }
NFC_INLINE hv hv_rcp(hv x, const nl_rcp_t *e) { (void)e; hv r; NL_EACH r.v[i] = nl_rcp(x.v[i]); return r; }
NFC_INLINE fv fv_load(const f32 *p) { fv r; NL_EACH r.v[i] = p[i]; return r; }
typedef struct { f32 v[32]; } qv;
#define NQ_EACH for (int i = 0; i < 32; i++)
NFC_INLINE qv fv_quarter(fv a, int q) { qv r; NQ_EACH r.v[i] = a.v[64 * (q >> 1) + 2 * i + (q & 1)]; return r; }
NFC_INLINE qv qv_load(const f32 *p) { qv r; NQ_EACH r.v[i] = p[i]; return r; }
NFC_INLINE void qv_store(f32 *p, qv a) { NQ_EACH p[i] = a.v[i]; }
NFC_INLINE qv qv_add(qv a, qv b) { qv r; NQ_EACH r.v[i] = a.v[i] + b.v[i]; return r; }
NFC_INLINE qv qv_mul(qv a, qv b) { qv r; NQ_EACH r.v[i] = a.v[i] * b.v[i]; return r; }
NFC_INLINE qv qv_half(qv a) { qv r; NQ_EACH r.v[i] = nfc_h2f(0, nfc_f2h_rn(0, a.v[i])); return r; }
NFC_INLINE qv qv_rot(qv a, int k) { qv r; NQ_EACH r.v[i] = a.v[(i + k) & 31]; return r; }
#endif
// a * b + c and a * b of halves, each rounded to a half as __hfma and __hmul are
NFC_INLINE hv hv_fma(hv a, hv b, hv c) { return hv_of(fv_add(fv_mulh(a, b), fv_of(c))); }
NFC_INLINE hv hv_mul(hv a, hv b) { return hv_of(fv_mulh(a, b)); }
#endif
