# frozen_string_literal: true
# The group-wise int4 HMX GEMM (Hexagon V68+) of the tinygrad fork's DSP path in Ruby: the kernel, its weight packer and the
# quantizer that feeds it (docs/notes/uop-hmx-q4.md).
#
# Ports, from onnxsim/tinygrad (branch q8b-qwen3-hmx-q4-threads, be988c8ef):
#   - test/external/dsp/hand/q4/hmx_q4.h, the kernel (emit_hmx_q4_h, verbatim: threaded with G_SKEL_POOL, compile-only with HMX_REF)
#   - test/external/dsp/hand/q4/sim_q4.c, its hexagon-sim check against a double reference (emit_sim_q4_c, verbatim)
#   - tinygrad/nn/onnx.py pack_int4_hmx, the codes' tile-major layout and the scales' lanes (pack_int4_hmx)
#   - the decoding of plamo3_onnx._qconst4_grouped's packed nibbles that nn/onnx.py's ONNX_Q4_HMX match does (unpack_qconst4)
#   - tools/hexagon-llm/qwen3/export_blocks.py quant_g128, the symmetric absmax / 7 quantizer (quant_g128)
# with no Python or tinygrad dependency. Weights are flat row-major arrays: q[k * n_cols + n].
module UopGen
  module HMXQ4
    class Error < StandardError; end

    GROUP = 128
    TILE = 32
    MAX_M = 32
    MAX_K = 10_240

    # HMX fp16 tile halfword of (row i, column j) in a 32 x 32 tile (hmx_q4.h __Q4_IDX)
    def self.tile_idx(i, j) = 64 * (i / 2) + 2 * j + (i % 2)

    # IEEE binary16 bits of a float, rounded to nearest even (numpy's astype(np.float16)), subnormals and overflow to infinity included
    def self.f16_bits(x)
      x = x.to_f
      return 0x7e00 if x.nan?
      sign = x.negative? || (x.zero? && 1.0 / x < 0) ? 0x8000 : 0
      a = x.abs
      return sign | 0x7c00 if a.infinite?
      return sign if a.zero?
      e = Math.frexp(a)[1] - 1                  # a = m * 2^e, 1 <= m < 2
      e = -14 if e < -14                        # subnormal: fixed exponent, fewer mantissa bits
      q = a * 2.0**(10 - e)                     # the significand in units of the last place (exact: a power-of-two scale)
      r = q.floor
      frac = q - r
      r += 1 if frac > 0.5 || (frac == 0.5 && r.odd?)
      if r >= 2048 then r >>= 1; e += 1 end     # rounding carried into the next binade
      return sign | 0x7c00 if e > 15
      return sign | r if r < 1024               # subnormal (e == -14)
      sign | ((e + 15) << 10) | (r - 1024)
    end

    def self.f16_value(bits)
      s = bits & 0x8000 != 0 ? -1.0 : 1.0
      e, m = (bits >> 10) & 31, bits & 1023
      return s * (m.zero? ? Float::INFINITY : Float::NAN) if e == 31
      e.zero? ? s * m * 2.0**-24 : s * (1024 + m) * 2.0**(e - 25)
    end

    def self.f32(x) = [x.to_f].pack("e").unpack1("e")

    def self.check_shape(k, n)
      raise Error, "K must be a positive multiple of #{GROUP}, at most #{MAX_K} (got #{k})" unless k.positive? && (k % GROUP).zero? && k <= MAX_K
      raise Error, "N must be a positive multiple of #{TILE} (got #{n})" unless n.positive? && (n % TILE).zero?
    end

    # w (k x n fp32 values) -> [q (k x n ints in -8..7), s (k / 128 x n fp32 scales)]: per (group of 128 rows, column)
    # s = absmax / 7 (1 for an all-zero group), q = clip(round_half_even(w / s), -8, 7), all in fp32 as numpy computes it
    def self.quant_g128(w, k, n)
      raise Error, "w has #{w.size} values, not #{k} x #{n}" unless w.size == k * n
      raise Error, "K must be a multiple of #{GROUP} (got #{k})" unless (k % GROUP).zero?
      q = Array.new(k * n, 0)
      s = Array.new((k / GROUP) * n, 0.0)
      (k / GROUP).times do |g|
        n.times do |c|
          amax = 0.0
          GROUP.times { |r| v = f32(w[(g * GROUP + r) * n + c]).abs; amax = v if v > amax }
          amax = 1.0 if amax.zero?
          sc = f32(amax / 7.0)
          s[g * n + c] = sc
          GROUP.times do |r|
            i = (g * GROUP + r) * n + c
            q[i] = f32(f32(w[i]) / sc).round(half: :even).clamp(-8, 7)
          end
        end
      end
      [q, s]
    end

    # plamo3_onnx._qconst4_grouped's packed bytes (k / 2 x n: row r holds code rows 2r in the low nibble and 2r + 1 in the high
    # one, each code + 8) -> q (k x n)
    def self.unpack_qconst4(packed, k2, n)
      raise Error, "packed has #{packed.size} bytes, not #{k2} x #{n}" unless packed.size == k2 * n
      q = Array.new(2 * k2 * n)
      k2.times do |r|
        n.times do |c|
          b = packed[r * n + c]
          q[(2 * r) * n + c] = (b % 16) - 8
          q[(2 * r + 1) * n + c] = (b / 16) - 8
        end
      end
      q
    end

    # q (k x n ints in -8..7) and s (k / 128 x n fp16 bits) -> [codes, sc] in the kernel's layout:
    #   codes: (n / 32, k / 32, 512) bytes. Tile (nb, kb) holds the 32 x 32 block's codes + 8 in HMX halfword order (tile_idx);
    #          byte j has halfword 128 (j / 128) + (j % 2 ? 64 : 0) + (j % 128) / 2 in its low nibble and that + 512 in its high one
    #   sc:    (n / 32, k / 128, 64) fp16 bits. Lane h of (nb, g) is the scale of column 32 nb + h / 2 in group g
    def self.pack_int4_hmx(q, s, k, n)
      check_shape(k, n)
      raise Error, "q has #{q.size} codes, not #{k} x #{n}" unless q.size == k * n
      raise Error, "s has #{s.size} scales, not #{k / GROUP} x #{n}" unless s.size == (k / GROUP) * n
      raise Error, "codes must be in -8..7" unless q.all? { |v| v.between?(-8, 7) }
      nt, kt, ng = n / TILE, k / TILE, k / GROUP
      codes = Array.new(nt * kt * 512, 0)
      tl = Array.new(1024, 0)
      nt.times do |nb|
        kt.times do |kb|
          TILE.times { |r| TILE.times { |c| tl[tile_idx(r, c)] = q[(kb * TILE + r) * n + nb * TILE + c] + 8 } }
          base = (nb * kt + kb) * 512
          512.times do |j|
            m, b = j / 128, j % 128
            hl = 128 * m + (b.even? ? b / 2 : 64 + b / 2)
            codes[base + j] = (tl[hl] & 15) | ((tl[hl + 512] & 15) << 4)
          end
        end
      end
      sc = Array.new(nt * ng * 64, 0)
      nt.times { |nb| ng.times { |g| 64.times { |h| sc[(nb * ng + g) * 64 + h] = s[g * n + nb * TILE + h / 2] } } }
      [codes, sc]
    end

    # The fork's ONNX_Q4_HMX path end to end on the host: packed ONNX nibbles and fp32 group scales -> the kernel's operands
    def self.pack_from_onnx(packed, scales, k, n)
      pack_int4_hmx(unpack_qconst4(packed, k / 2, n), scales.map { |v| f16_bits(v) }, k, n)
    end

    # The C equivalent of pack_int4_hmx (sim_q4.c's packing loop), for checking the Ruby layout against compiled code
    def self.emit_pack_c
      <<~'C'
        #include <stdint.h>
        #include <stddef.h>
        /* q: K x N codes in -8..7 (int8, row-major); s: K/128 x N fp16 bits -> codes (N/32, K/32, 512), sc (N/32, K/128, 64) */
        static void hmx_q4_pack(const int8_t* q, const uint16_t* s, int K, int N, uint8_t* codes, uint16_t* sc) {
          int kt = K / 32, nt = N / 32, ng = K / 128;
          for (int nb = 0; nb < nt; nb++)
            for (int kb = 0; kb < kt; kb++) {
              int tl[1024];
              for (int k = 0; k < 32; k++)
                for (int c = 0; c < 32; c++) tl[64 * (k / 2) + 2 * c + (k % 2)] = q[(size_t)(kb * 32 + k) * N + nb * 32 + c] + 8;
              uint8_t* out = codes + ((size_t)nb * kt + kb) * 512;
              for (int j = 0; j < 512; j++) {
                int m = j / 128, b = j % 128, hl = 128 * m + (b % 2 == 0 ? b / 2 : 64 + b / 2);
                out[j] = (uint8_t)((tl[hl] & 15) | ((tl[hl + 512] & 15) << 4));
              }
            }
          for (int nb = 0; nb < nt; nb++)
            for (int g = 0; g < ng; g++)
              for (int h = 0; h < 64; h++) sc[((size_t)nb * ng + g) * 64 + h] = s[(size_t)g * N + nb * 32 + h / 2];
        }
      C
    end

    # hmx_q4.h: __hmx_q4_gemm(C, A, codes, sc, M, K, N), C (M x N) fp16 = A (M x K) fp16 @ the packed int4 weight. M <= 32,
    # K <= 10240 (% 128), N % 32. Needs __hmx_vtcm (the caller's VTCM base) and the HMX powered and locked by the caller
    def self.emit_hmx_q4_h
      <<~'C'
/* Group-wise int4 weight GEMM on the HMX: C (M, N) fp16 = A (M, K) fp16 @ W, W = int4 codes (the PLaMo 3 layout: K rows in
 * groups of 128 with one fp16 scale per (group, column)). Self-contained (the HMX helpers are copies under __q4_ names), so it
 * can be concatenated into a generated kernel's prelude (nn/onnx.py _matmul_q4) or compiled on its own (sim_q4.c).
 *
 * Operands: A fp16 row-major (M, K), M <= 32; codes tile-major uint8 (N/32, K/32, 512): tile (nb, kb) holds 512 bytes, byte j =
 * code(halfword 128*(j/128) + (b%2 ? 64 : 0) + b/2) in the low nibble and code(+512) in the high nibble, b = j%128, codes
 * q + 8 in 0..15 (the layout of hmx_gemm_client.c mode 5); sc: fp16 (N/32, K/128, 64): lane h of (nb, g) = scale(group g,
 * column 32 nb + h/2), so one 128-byte vector per (nb, g). C fp16 row-major (M, N).
 *
 * Per 32-column block, for each group of 4 K tiles: the 4 weight tiles are expanded from the codes into VTCM (vlut16, whose
 * table entry e is read from halfword 2e), one HMX MAC over the group's K tiles gives an fp16 partial tile, and the partial is
 * multiplied by the group's scales and added into an fp32 (qf32) accumulator. One fp16 rounding of the sum at the end.
 * The scale is per group, so it cannot be applied once after the whole K reduction (the per-column variant measured 9363
 * elements past fp16 rounding at 2560 x 2560, this one none on hexagon-sim).
 * VTCM (from __hmx_vtcm): table @0, partial tile @2 KB, weight tiles @4 KB (8 KB), A tiles @256 KB (K/32 tiles, 2 KB each).
 * A group's 8 KB span never crosses a 256 KB window, so K up to 10240 works with HMX_VTCM_KB >= 1024 (PLaMo's down projection).
 * The caller sets up the HMX power and context. */
#ifndef HMX_Q4_H
#define HMX_Q4_H
#include <stdint.h>
#include <string.h>
#include <hexagon_types.h>
#include <hexagon_protos.h>
#ifdef HMX_REF
/* the qemu build only has to compile this (the kernel runs on hexagon-sim or the phone): no VTCM there */
static inline unsigned char* __q4_vtcm(void) { return (unsigned char*)0; }
#else
extern unsigned char* __hmx_vtcm;
static inline unsigned char* __q4_vtcm(void) { return __hmx_vtcm; }
#endif
#define __Q4_TILE_BYTES 2048
#define __Q4_IDX(i, j) (64 * ((i) / 2) + 2 * (j) + ((i) % 2))
typedef HVX_Vector __attribute__((aligned(1))) __q4_uvec;
/* DDR -> L2 prefetch of n bytes (l2fetch boxes of 128-byte rows) */
static inline void __q4_prefetch(const void* p, size_t n) {
  const unsigned char* b = (const unsigned char*)p;
  for (size_t off = 0; off < n; off += 255 * 128) {
    size_t rows = (n - off + 127) / 128;
    if (rows > 255) rows = 255;
    unsigned rt = (128u << 16) | (128u << 8) | (unsigned)rows;
    __asm__ volatile("l2fetch(%0, %1)" ::"r"(b + off), "r"(rt));
  }
}
/* one l2fetch box: height rows of width bytes, stride apart (16-bit fields) */
static inline void __q4_box(const void* p, unsigned width, unsigned height) {
  unsigned long long d = ((unsigned long long)width << 32) | ((unsigned long long)width << 16) | height;
  __asm__ volatile("l2fetch(%0, %1)" ::"r"(p), "r"(d));
}
#ifdef HMX_REF
/* the qemu build (MOCKDSP's -DHMX_REF) has no HMX: it only has to compile; the kernel runs on hexagon-sim or the phone */
static inline void __q4_set_table(const void* t) { (void)t; }
static inline void __q4_mac(const void* a, const void* w, int ktiles) { (void)a; (void)w; (void)ktiles; }
static inline void __q4_store(void* c) { (void)c; }
#else
static inline void __q4_set_table(const void* t) { __asm__ volatile("bias = mxmem(%0)" ::"r"(t) : "memory"); }
static inline void __q4_mac(const void* a, const void* w, int ktiles) {
  /* ktiles <= 32 (one fp16 load pair) */
  int lim = ktiles * __Q4_TILE_BYTES - 1;
  __asm__ volatile("{ activation.hf = mxmem(%0,%1):deep\n weight.hf = mxmem(%2,%3) }" ::"r"(a), "r"(lim), "r"(w), "r"(lim)
                   : "memory");
}
static inline void __q4_store(void* c) { __asm__ volatile("mxmem(%0,%1):after.hf = acc" ::"r"(c), "r"(0) : "memory"); }
#endif
/* A (M, K) fp16 row-major -> the K/32 activation tiles at out (tile j at out + 1024 j halfwords), rows >= M zero.
 * The next row pair is prefetched while this one packs (the rows are read from DDR once, 2 KB per tile row). */
static inline void __q4_pack_a(const uint16_t* A, int M, int K, uint16_t* out) {
  int kt = K / 32;
  HVX_Vector z = Q6_V_vzero();
  for (int p = 0; p < 16; p++) {
    if (2 * p + 2 < M) __q4_prefetch(A + (size_t)(2 * p + 2) * K, (size_t)K * 2);
    if (2 * p + 3 < M) __q4_prefetch(A + (size_t)(2 * p + 3) * K, (size_t)K * 2);
    int r0 = 2 * p, r1 = r0 + 1;
    const uint16_t* a0 = r0 < M ? A + (size_t)r0 * K : NULL;
    const uint16_t* a1 = r1 < M ? A + (size_t)r1 * K : NULL;
    for (int j = 0; j < kt; j += 2) {
      HVX_Vector v0 = a0 ? *(const __q4_uvec*)(a0 + 32 * j) : z, v1 = a1 ? *(const __q4_uvec*)(a1 + 32 * j) : z;
      HVX_VectorPair s = Q6_W_vshuff_VVR(v1, v0, -2);
      *(HVX_Vector*)(out + (size_t)j * 1024 + 64 * p) = Q6_V_lo_W(s);
      if (j + 1 < kt) *(HVX_Vector*)(out + (size_t)(j + 1) * 1024 + 64 * p) = Q6_V_hi_W(s);
    }
  }
}
static const unsigned short __q4_lut_bits[16] = {0xC800, 0xC700, 0xC600, 0xC500, 0xC400, 0xC200, 0xC000, 0xBC00,
                                                 0x0000, 0x3C00, 0x4000, 0x4200, 0x4400, 0x4500, 0x4600, 0x4700};
/* 512 code bytes -> one 32x32 fp16 weight tile (q values, -8..7) in HMX tile layout */
static inline void __q4_expand_tile(__fp16* dst, const unsigned char* src, HVX_Vector lut) {
  HVX_Vector m4 = Q6_Vb_vsplat_R(0x0F);
  for (int m = 0; m < 4; m++) {
    HVX_Vector v = *(const __q4_uvec*)(src + 128 * m);
    HVX_VectorPair pl = Q6_Wh_vlut16_VbVhR(Q6_V_vand_VV(v, m4), lut, 0);
    HVX_VectorPair ph = Q6_Wh_vlut16_VbVhR(Q6_V_vand_VV(Q6_Vub_vlsr_VubR(v, 4), m4), lut, 0);
    __fp16* lo = dst + 128 * m;
    __fp16* hi = dst + 512 + 128 * m;
    *(HVX_Vector*)lo = Q6_V_lo_W(pl);
    *(HVX_Vector*)(lo + 64) = Q6_V_hi_W(pl);
    *(HVX_Vector*)hi = Q6_V_lo_W(ph);
    *(HVX_Vector*)(hi + 64) = Q6_V_hi_W(ph);
  }
}
/* 4 weight tiles of one group (2 KB of codes) in one pass: all 16 code vectors are loaded first, then the nibble splits
 * and vlut16s, so the independent chains overlap (the one-tile loop of __q4_expand_tile was ~2x slower on V69). */
static inline void __q4_expand4(__fp16* W, const unsigned char* src, HVX_Vector lut) {
  const HVX_Vector m4 = Q6_Vb_vsplat_R(0x0F);
  HVX_Vector v0 = *(const __q4_uvec*)(src + 0),    v1 = *(const __q4_uvec*)(src + 128),  v2 = *(const __q4_uvec*)(src + 256),  v3 = *(const __q4_uvec*)(src + 384);
  HVX_Vector v4 = *(const __q4_uvec*)(src + 512),  v5 = *(const __q4_uvec*)(src + 640),  v6 = *(const __q4_uvec*)(src + 768),  v7 = *(const __q4_uvec*)(src + 896);
  HVX_Vector v8 = *(const __q4_uvec*)(src + 1024), v9 = *(const __q4_uvec*)(src + 1152), va = *(const __q4_uvec*)(src + 1280), vb = *(const __q4_uvec*)(src + 1408);
  HVX_Vector vc = *(const __q4_uvec*)(src + 1536), vd = *(const __q4_uvec*)(src + 1664), ve = *(const __q4_uvec*)(src + 1792), vf = *(const __q4_uvec*)(src + 1920);
  HVX_VectorPair p0 = Q6_Wh_vlut16_VbVhR(Q6_V_vand_VV(v0, m4), lut, 0), q0 = Q6_Wh_vlut16_VbVhR(Q6_V_vand_VV(Q6_Vub_vlsr_VubR(v0, 4), m4), lut, 0);
  HVX_VectorPair p1 = Q6_Wh_vlut16_VbVhR(Q6_V_vand_VV(v1, m4), lut, 0), q1 = Q6_Wh_vlut16_VbVhR(Q6_V_vand_VV(Q6_Vub_vlsr_VubR(v1, 4), m4), lut, 0);
  HVX_VectorPair p2 = Q6_Wh_vlut16_VbVhR(Q6_V_vand_VV(v2, m4), lut, 0), q2 = Q6_Wh_vlut16_VbVhR(Q6_V_vand_VV(Q6_Vub_vlsr_VubR(v2, 4), m4), lut, 0);
  HVX_VectorPair p3 = Q6_Wh_vlut16_VbVhR(Q6_V_vand_VV(v3, m4), lut, 0), q3 = Q6_Wh_vlut16_VbVhR(Q6_V_vand_VV(Q6_Vub_vlsr_VubR(v3, 4), m4), lut, 0);
  HVX_VectorPair p4 = Q6_Wh_vlut16_VbVhR(Q6_V_vand_VV(v4, m4), lut, 0), q4 = Q6_Wh_vlut16_VbVhR(Q6_V_vand_VV(Q6_Vub_vlsr_VubR(v4, 4), m4), lut, 0);
  HVX_VectorPair p5 = Q6_Wh_vlut16_VbVhR(Q6_V_vand_VV(v5, m4), lut, 0), q5 = Q6_Wh_vlut16_VbVhR(Q6_V_vand_VV(Q6_Vub_vlsr_VubR(v5, 4), m4), lut, 0);
  HVX_VectorPair p6 = Q6_Wh_vlut16_VbVhR(Q6_V_vand_VV(v6, m4), lut, 0), q6 = Q6_Wh_vlut16_VbVhR(Q6_V_vand_VV(Q6_Vub_vlsr_VubR(v6, 4), m4), lut, 0);
  HVX_VectorPair p7 = Q6_Wh_vlut16_VbVhR(Q6_V_vand_VV(v7, m4), lut, 0), q7 = Q6_Wh_vlut16_VbVhR(Q6_V_vand_VV(Q6_Vub_vlsr_VubR(v7, 4), m4), lut, 0);
  HVX_VectorPair p8 = Q6_Wh_vlut16_VbVhR(Q6_V_vand_VV(v8, m4), lut, 0), q8 = Q6_Wh_vlut16_VbVhR(Q6_V_vand_VV(Q6_Vub_vlsr_VubR(v8, 4), m4), lut, 0);
  HVX_VectorPair p9 = Q6_Wh_vlut16_VbVhR(Q6_V_vand_VV(v9, m4), lut, 0), q9 = Q6_Wh_vlut16_VbVhR(Q6_V_vand_VV(Q6_Vub_vlsr_VubR(v9, 4), m4), lut, 0);
  HVX_VectorPair pa = Q6_Wh_vlut16_VbVhR(Q6_V_vand_VV(va, m4), lut, 0), qa = Q6_Wh_vlut16_VbVhR(Q6_V_vand_VV(Q6_Vub_vlsr_VubR(va, 4), m4), lut, 0);
  HVX_VectorPair pb = Q6_Wh_vlut16_VbVhR(Q6_V_vand_VV(vb, m4), lut, 0), qb = Q6_Wh_vlut16_VbVhR(Q6_V_vand_VV(Q6_Vub_vlsr_VubR(vb, 4), m4), lut, 0);
  HVX_VectorPair pc = Q6_Wh_vlut16_VbVhR(Q6_V_vand_VV(vc, m4), lut, 0), qc = Q6_Wh_vlut16_VbVhR(Q6_V_vand_VV(Q6_Vub_vlsr_VubR(vc, 4), m4), lut, 0);
  HVX_VectorPair pd = Q6_Wh_vlut16_VbVhR(Q6_V_vand_VV(vd, m4), lut, 0), qd = Q6_Wh_vlut16_VbVhR(Q6_V_vand_VV(Q6_Vub_vlsr_VubR(vd, 4), m4), lut, 0);
  HVX_VectorPair pe = Q6_Wh_vlut16_VbVhR(Q6_V_vand_VV(ve, m4), lut, 0), qe = Q6_Wh_vlut16_VbVhR(Q6_V_vand_VV(Q6_Vub_vlsr_VubR(ve, 4), m4), lut, 0);
  HVX_VectorPair pf = Q6_Wh_vlut16_VbVhR(Q6_V_vand_VV(vf, m4), lut, 0), qf = Q6_Wh_vlut16_VbVhR(Q6_V_vand_VV(Q6_Vub_vlsr_VubR(vf, 4), m4), lut, 0);
#define __Q4_ST(T, m, P, Q) { __fp16* lo = (T) + 128 * (m); __fp16* hi = (T) + 512 + 128 * (m); \
    *(HVX_Vector*)lo = Q6_V_lo_W(P); *(HVX_Vector*)(lo + 64) = Q6_V_hi_W(P); \
    *(HVX_Vector*)hi = Q6_V_lo_W(Q); *(HVX_Vector*)(hi + 64) = Q6_V_hi_W(Q); }
  __Q4_ST(W, 0, p0, q0) __Q4_ST(W, 1, p1, q1) __Q4_ST(W, 2, p2, q2) __Q4_ST(W, 3, p3, q3)
  __Q4_ST(W + 1024, 0, p4, q4) __Q4_ST(W + 1024, 1, p5, q5) __Q4_ST(W + 1024, 2, p6, q6) __Q4_ST(W + 1024, 3, p7, q7)
  __Q4_ST(W + 2048, 0, p8, q8) __Q4_ST(W + 2048, 1, p9, q9) __Q4_ST(W + 2048, 2, pa, qa) __Q4_ST(W + 2048, 3, pb, qb)
  __Q4_ST(W + 3072, 0, pc, qc) __Q4_ST(W + 3072, 1, pd, qd) __Q4_ST(W + 3072, 2, pe, qe) __Q4_ST(W + 3072, 3, pf, qf)
#undef __Q4_ST
}
/* Groups of 4 K tiles: expand the 4 weight tiles into VTCM, one HMX MAC gives the group's fp16 partial tile, stored to its
 * own VTCM slot. After the K loop the slots are multiplied by their group scales and summed, two passes of 8 output vectors
 * with the 16 qf32 accumulators in registers (an array would be kept in memory and serialize the loop). The codes (2 KB) and
 * scales (128 B) of a group are prefetched __Q4_PF groups ahead; the stream is contiguous across column blocks. Summation
 * order per output element is the same as the per-group loop, so the result is bit-identical to it. */
/* the scale-and-sum epilogue of column block nb from its partial tiles PSb, then the block's rows to C */
static inline void __q4_epilogue(__fp16* C, const __fp16* PSb, __fp16* OUT, const __fp16* sc, int M, int N, int ng, int nb) {
    for (int hf = 0; hf < 2; hf++) {
    HVX_Vector a0l = Q6_V_vzero(), a0h = Q6_V_vzero();
    HVX_Vector a1l = Q6_V_vzero(), a1h = Q6_V_vzero();
    HVX_Vector a2l = Q6_V_vzero(), a2h = Q6_V_vzero();
    HVX_Vector a3l = Q6_V_vzero(), a3h = Q6_V_vzero();
    HVX_Vector a4l = Q6_V_vzero(), a4h = Q6_V_vzero();
    HVX_Vector a5l = Q6_V_vzero(), a5h = Q6_V_vzero();
    HVX_Vector a6l = Q6_V_vzero(), a6h = Q6_V_vzero();
    HVX_Vector a7l = Q6_V_vzero(), a7h = Q6_V_vzero();
      for (int g = 0; g < ng; g++) {
        HVX_Vector s = *(const HVX_Vector*)(sc + ((size_t)nb * ng + g) * 64);
        const HVX_Vector* pg = (const HVX_Vector*)(PSb + (size_t)g * 1024) + 8 * hf;
      { HVX_VectorPair w = Q6_Wqf32_vmpy_VhfVhf(pg[0], s); a0l = Q6_Vqf32_vadd_Vqf32Vqf32(a0l, Q6_V_lo_W(w)); a0h = Q6_Vqf32_vadd_Vqf32Vqf32(a0h, Q6_V_hi_W(w)); }
      { HVX_VectorPair w = Q6_Wqf32_vmpy_VhfVhf(pg[1], s); a1l = Q6_Vqf32_vadd_Vqf32Vqf32(a1l, Q6_V_lo_W(w)); a1h = Q6_Vqf32_vadd_Vqf32Vqf32(a1h, Q6_V_hi_W(w)); }
      { HVX_VectorPair w = Q6_Wqf32_vmpy_VhfVhf(pg[2], s); a2l = Q6_Vqf32_vadd_Vqf32Vqf32(a2l, Q6_V_lo_W(w)); a2h = Q6_Vqf32_vadd_Vqf32Vqf32(a2h, Q6_V_hi_W(w)); }
      { HVX_VectorPair w = Q6_Wqf32_vmpy_VhfVhf(pg[3], s); a3l = Q6_Vqf32_vadd_Vqf32Vqf32(a3l, Q6_V_lo_W(w)); a3h = Q6_Vqf32_vadd_Vqf32Vqf32(a3h, Q6_V_hi_W(w)); }
      { HVX_VectorPair w = Q6_Wqf32_vmpy_VhfVhf(pg[4], s); a4l = Q6_Vqf32_vadd_Vqf32Vqf32(a4l, Q6_V_lo_W(w)); a4h = Q6_Vqf32_vadd_Vqf32Vqf32(a4h, Q6_V_hi_W(w)); }
      { HVX_VectorPair w = Q6_Wqf32_vmpy_VhfVhf(pg[5], s); a5l = Q6_Vqf32_vadd_Vqf32Vqf32(a5l, Q6_V_lo_W(w)); a5h = Q6_Vqf32_vadd_Vqf32Vqf32(a5h, Q6_V_hi_W(w)); }
      { HVX_VectorPair w = Q6_Wqf32_vmpy_VhfVhf(pg[6], s); a6l = Q6_Vqf32_vadd_Vqf32Vqf32(a6l, Q6_V_lo_W(w)); a6h = Q6_Vqf32_vadd_Vqf32Vqf32(a6h, Q6_V_hi_W(w)); }
      { HVX_VectorPair w = Q6_Wqf32_vmpy_VhfVhf(pg[7], s); a7l = Q6_Vqf32_vadd_Vqf32Vqf32(a7l, Q6_V_lo_W(w)); a7h = Q6_Vqf32_vadd_Vqf32Vqf32(a7h, Q6_V_hi_W(w)); }
      }
    ((HVX_Vector*)OUT)[8 * hf + 0] = Q6_Vhf_equals_Wqf32(Q6_W_vcombine_VV(a0h, a0l));
    ((HVX_Vector*)OUT)[8 * hf + 1] = Q6_Vhf_equals_Wqf32(Q6_W_vcombine_VV(a1h, a1l));
    ((HVX_Vector*)OUT)[8 * hf + 2] = Q6_Vhf_equals_Wqf32(Q6_W_vcombine_VV(a2h, a2l));
    ((HVX_Vector*)OUT)[8 * hf + 3] = Q6_Vhf_equals_Wqf32(Q6_W_vcombine_VV(a3h, a3l));
    ((HVX_Vector*)OUT)[8 * hf + 4] = Q6_Vhf_equals_Wqf32(Q6_W_vcombine_VV(a4h, a4l));
    ((HVX_Vector*)OUT)[8 * hf + 5] = Q6_Vhf_equals_Wqf32(Q6_W_vcombine_VV(a5h, a5l));
    ((HVX_Vector*)OUT)[8 * hf + 6] = Q6_Vhf_equals_Wqf32(Q6_W_vcombine_VV(a6h, a6l));
    ((HVX_Vector*)OUT)[8 * hf + 7] = Q6_Vhf_equals_Wqf32(Q6_W_vcombine_VV(a7h, a7l));
    }
    for (int v = 0; v < 16; v++) {
      HVX_Vector x = ((const HVX_Vector*)OUT)[v];
      HVX_VectorPair d = Q6_W_vdeal_VVR(x, x, -2);
      unsigned short t0[64] __attribute__((aligned(128))), t1[64] __attribute__((aligned(128)));
      *(HVX_Vector*)t0 = Q6_V_lo_W(d);
      *(HVX_Vector*)t1 = Q6_V_hi_W(d);
      uint32_t* c0 = (uint32_t*)(C + (size_t)(2 * v) * N + 32 * nb);
      const uint32_t* w0 = (const uint32_t*)t0;
      if (2 * v < M) for (int k = 0; k < 16; k++) c0[k] = w0[k];
      if (2 * v + 1 < M) {
        uint32_t* c1 = (uint32_t*)(C + (size_t)(2 * v + 1) * N + 32 * nb);
        const uint32_t* w1 = (const uint32_t*)t1;
        for (int k = 0; k < 16; k++) c1[k] = w1[k];
      }
    }
}
#define __Q4_PF 16
static void __hmx_q4_gemm1(__fp16* C, const __fp16* A, const unsigned char* codes, const __fp16* sc, int M, int K, int N) {
  unsigned char* vt = __q4_vtcm();
  __fp16* tbl = (__fp16*)(vt + 0);
  __fp16* W = (__fp16*)(vt + 4096);
  __fp16* PS = (__fp16*)(vt + 16384);                                 /* K/128 partial tiles, 2 KB each */
  __fp16* OUT = (__fp16*)(vt + 16384 + (size_t)(K / 128) * 2048);     /* the 16 output vectors of a column block */
  __fp16* At = (__fp16*)(vt + 262144);
  const int kt = K / 32, ng = K / 128, nt = N / 32;
  const size_t total_groups = (size_t)nt * ng;
  for (int j = 0; j < 64; j++) ((unsigned*)tbl)[j] = 0;  /* zero bias */
  __q4_box(sc, 128, ng);
  __q4_pack_a((const uint16_t*)A, M, K, (uint16_t*)At);
  __q4_box(codes, 2048, ng);
  unsigned short lv[64] __attribute__((aligned(128)));
  for (int i = 0; i < 64; i++) lv[i] = (i % 2 == 0 && i / 2 < 16) ? __q4_lut_bits[i / 2] : 0;
  HVX_Vector lut = *(HVX_Vector*)lv;
  for (int nb = 0; nb < nt; nb++) {
    for (int g = 0; g < ng; g++) {
      size_t G = (size_t)nb * ng + g;
      /* one l2fetch box per stream and column block (a new l2fetch replaces the one in flight): the next block's codes at
       * its start, its scales half way through */
      if (nb + 1 < nt && g == 0) __q4_box(codes + (G + ng) * 2048, 2048, ng);
      if (nb + 1 < nt && g == ng / 2) __q4_box(sc + (size_t)(nb + 1) * ng * 64, 128, ng);
      __q4_expand4(W, codes + ((size_t)nb * kt + 4 * g) * 512, lut);
      __q4_set_table(tbl);
      __q4_mac(At + 4 * g * 1024, W, 4);
      __q4_store(PS + (size_t)g * 1024);
    }
    for (int hf = 0; hf < 2; hf++) {
    HVX_Vector a0l = Q6_V_vzero(), a0h = Q6_V_vzero();
    HVX_Vector a1l = Q6_V_vzero(), a1h = Q6_V_vzero();
    HVX_Vector a2l = Q6_V_vzero(), a2h = Q6_V_vzero();
    HVX_Vector a3l = Q6_V_vzero(), a3h = Q6_V_vzero();
    HVX_Vector a4l = Q6_V_vzero(), a4h = Q6_V_vzero();
    HVX_Vector a5l = Q6_V_vzero(), a5h = Q6_V_vzero();
    HVX_Vector a6l = Q6_V_vzero(), a6h = Q6_V_vzero();
    HVX_Vector a7l = Q6_V_vzero(), a7h = Q6_V_vzero();
      for (int g = 0; g < ng; g++) {
        HVX_Vector s = *(const HVX_Vector*)(sc + ((size_t)nb * ng + g) * 64);
        const HVX_Vector* pg = (const HVX_Vector*)(PS + (size_t)g * 1024) + 8 * hf;
      { HVX_VectorPair w = Q6_Wqf32_vmpy_VhfVhf(pg[0], s); a0l = Q6_Vqf32_vadd_Vqf32Vqf32(a0l, Q6_V_lo_W(w)); a0h = Q6_Vqf32_vadd_Vqf32Vqf32(a0h, Q6_V_hi_W(w)); }
      { HVX_VectorPair w = Q6_Wqf32_vmpy_VhfVhf(pg[1], s); a1l = Q6_Vqf32_vadd_Vqf32Vqf32(a1l, Q6_V_lo_W(w)); a1h = Q6_Vqf32_vadd_Vqf32Vqf32(a1h, Q6_V_hi_W(w)); }
      { HVX_VectorPair w = Q6_Wqf32_vmpy_VhfVhf(pg[2], s); a2l = Q6_Vqf32_vadd_Vqf32Vqf32(a2l, Q6_V_lo_W(w)); a2h = Q6_Vqf32_vadd_Vqf32Vqf32(a2h, Q6_V_hi_W(w)); }
      { HVX_VectorPair w = Q6_Wqf32_vmpy_VhfVhf(pg[3], s); a3l = Q6_Vqf32_vadd_Vqf32Vqf32(a3l, Q6_V_lo_W(w)); a3h = Q6_Vqf32_vadd_Vqf32Vqf32(a3h, Q6_V_hi_W(w)); }
      { HVX_VectorPair w = Q6_Wqf32_vmpy_VhfVhf(pg[4], s); a4l = Q6_Vqf32_vadd_Vqf32Vqf32(a4l, Q6_V_lo_W(w)); a4h = Q6_Vqf32_vadd_Vqf32Vqf32(a4h, Q6_V_hi_W(w)); }
      { HVX_VectorPair w = Q6_Wqf32_vmpy_VhfVhf(pg[5], s); a5l = Q6_Vqf32_vadd_Vqf32Vqf32(a5l, Q6_V_lo_W(w)); a5h = Q6_Vqf32_vadd_Vqf32Vqf32(a5h, Q6_V_hi_W(w)); }
      { HVX_VectorPair w = Q6_Wqf32_vmpy_VhfVhf(pg[6], s); a6l = Q6_Vqf32_vadd_Vqf32Vqf32(a6l, Q6_V_lo_W(w)); a6h = Q6_Vqf32_vadd_Vqf32Vqf32(a6h, Q6_V_hi_W(w)); }
      { HVX_VectorPair w = Q6_Wqf32_vmpy_VhfVhf(pg[7], s); a7l = Q6_Vqf32_vadd_Vqf32Vqf32(a7l, Q6_V_lo_W(w)); a7h = Q6_Vqf32_vadd_Vqf32Vqf32(a7h, Q6_V_hi_W(w)); }
      }
    ((HVX_Vector*)OUT)[8 * hf + 0] = Q6_Vhf_equals_Wqf32(Q6_W_vcombine_VV(a0h, a0l));
    ((HVX_Vector*)OUT)[8 * hf + 1] = Q6_Vhf_equals_Wqf32(Q6_W_vcombine_VV(a1h, a1l));
    ((HVX_Vector*)OUT)[8 * hf + 2] = Q6_Vhf_equals_Wqf32(Q6_W_vcombine_VV(a2h, a2l));
    ((HVX_Vector*)OUT)[8 * hf + 3] = Q6_Vhf_equals_Wqf32(Q6_W_vcombine_VV(a3h, a3l));
    ((HVX_Vector*)OUT)[8 * hf + 4] = Q6_Vhf_equals_Wqf32(Q6_W_vcombine_VV(a4h, a4l));
    ((HVX_Vector*)OUT)[8 * hf + 5] = Q6_Vhf_equals_Wqf32(Q6_W_vcombine_VV(a5h, a5l));
    ((HVX_Vector*)OUT)[8 * hf + 6] = Q6_Vhf_equals_Wqf32(Q6_W_vcombine_VV(a6h, a6l));
    ((HVX_Vector*)OUT)[8 * hf + 7] = Q6_Vhf_equals_Wqf32(Q6_W_vcombine_VV(a7h, a7l));
    }
    /* OUT vector v holds rows 2v (even halfwords) and 2v+1 (odd) of this column block, interleaved. vdeal splits them into
     * the two rows; each row's 32 columns go out as 16 aligned 32-bit words (C rows start 4-byte aligned) */
    for (int v = 0; v < 16; v++) {
      HVX_Vector x = ((const HVX_Vector*)OUT)[v];
      HVX_VectorPair d = Q6_W_vdeal_VVR(x, x, -2);
      unsigned short t0[64] __attribute__((aligned(128))), t1[64] __attribute__((aligned(128)));
      *(HVX_Vector*)t0 = Q6_V_lo_W(d);
      *(HVX_Vector*)t1 = Q6_V_hi_W(d);
      uint32_t* c0 = (uint32_t*)(C + (size_t)(2 * v) * N + 32 * nb);
      const uint32_t* w0 = (const uint32_t*)t0;
      for (int k = 0; k < 16; k++) c0[k] = w0[k];
      if (2 * v + 1 < M) {
        uint32_t* c1 = (uint32_t*)(C + (size_t)(2 * v + 1) * N + 32 * nb);
        const uint32_t* w1 = (const uint32_t*)t1;
        for (int k = 0; k < 16; k++) c1[k] = w1[k];
      }
    }
  }
}

#ifdef HMX_REF
static void __hmx_q4_gemm(__fp16* C, const __fp16* A, const unsigned char* codes, const __fp16* sc, int M, int K, int N) {
  __hmx_q4_gemm1(C, A, codes, sc, M, K, N);
}
#else
/* Threaded (the graph's DSP_THREADS pool, skel.c g_pool_run): helper threads expand groups, in order, into a ring of __Q4_S
 * VTCM slots; this thread (it holds the HMX lock) waits for each slot, MACs it, stores the partial, frees the slot, and runs
 * each column block's scale-and-sum epilogue. A slot's ready flag holds its group index + 1. */
/* G_SKEL_POOL: dsp_graph_v65.build links the kernel with skel.c's pool; other builds (sim_q4.c, hexsim's captured kernels) have no
 * pool and run the single-thread kernel */
#ifdef G_SKEL_POOL
extern int g_pool_size(void);
extern void g_pool_run(void (*f)(unsigned char**, int), unsigned char** R, int n, void (*h)(unsigned char**), unsigned char** hR);
#else
static inline int g_pool_size(void) { return 1; }
static inline void g_pool_run(void (*f)(unsigned char**, int), unsigned char** R, int n, void (*h)(unsigned char**), unsigned char** hR) {
  (void)f; (void)R; (void)n; (void)h; (void)hR;
}
#endif
#define __Q4_S 8
#define __Q4_B 4
/* slices, claimed in increasing order by the helpers: for each column block nb its ng groups (expand into the ring), then
 * the epilogue of block nb - 1 (none for nb = 0), and the last block's epilogue at the end. The consumer stores block nb's
 * partials into bank nb % __Q4_B, after that bank's previous epilogue (block nb - __Q4_B) has finished. */
typedef struct {
  HVX_Vector lut;
  __fp16 *C, *tbl, *ring, *PS, *OUT, *At;
  const __fp16* sc;
  const unsigned char* codes;
  int M, N, ng, nt, total, bank_tiles;
  volatile int consumed;
  volatile int ready[__Q4_S];
  volatile int bank_done[__Q4_B];
} __q4_job_t;
static __q4_job_t __q4_job __attribute__((aligned(128)));
static void __q4_slice(unsigned char** R, int s) {
  __q4_job_t* j = (__q4_job_t*)R;
  const int ng = j->ng, per = ng + 1;
  const int last = s == j->nt * per;  /* the last block's epilogue */
  const int nb = last ? j->nt : s / per, r = last ? ng : s % per;
  if (r < ng) {  /* group (nb, r) */
    const int G = nb * ng + r;
    while (G - j->consumed >= __Q4_S) { }
    /* the next block's codes in one l2fetch box, by whoever expands this block's first group */
    if (r == 0 && nb + 1 < j->nt) __q4_box(j->codes + (size_t)(nb + 1) * ng * 2048, 2048, ng);
    __q4_expand4(j->ring + (size_t)(G % __Q4_S) * 4096, j->codes + (size_t)G * 2048, j->lut);
    __asm__ volatile("barrier" ::: "memory");
    j->ready[G % __Q4_S] = G + 1;
    return;
  }
  const int e = nb - 1;  /* epilogue of block e (s == nt * per: the last block) */
  if (e < 0) return;
  /* the next block's scales, a block ahead of its epilogue (fetched just before use, 16 dependent DDR loads per block) */
  if (e + 1 < j->nt) __q4_box(j->sc + (size_t)(e + 1) * ng * 64, 128, ng);
  while (j->consumed < (e + 1) * ng) { }
  __q4_epilogue(j->C, j->PS + (size_t)(e % __Q4_B) * j->bank_tiles * 1024, j->OUT + (size_t)(e % __Q4_B) * 1024, j->sc, j->M,
                j->N, ng, e);
  __asm__ volatile("barrier" ::: "memory");
  j->bank_done[e % __Q4_B] = e + 1;
}
static void __q4_consume(unsigned char** R) {
  __q4_job_t* j = (__q4_job_t*)R;
  const int ng = j->ng;
  for (int G = 0; G < j->total; G++) {
    const int nb = G / ng, g = G % ng;
    if (g == 0 && nb >= __Q4_B) while (j->bank_done[nb % __Q4_B] != nb - __Q4_B + 1) { }
    while (j->ready[G % __Q4_S] != G + 1) { }
    __q4_set_table(j->tbl);
    __q4_mac(j->At + 4 * g * 1024, j->ring + (size_t)(G % __Q4_S) * 4096, 4);
    __q4_store(j->PS + ((size_t)(nb % __Q4_B) * j->bank_tiles + g) * 1024);
    __asm__ volatile("barrier" ::: "memory");
    j->consumed = G + 1;
  }
}
static void __hmx_q4_gemm(__fp16* C, const __fp16* A, const unsigned char* codes, const __fp16* sc, int M, int K, int N) {
  /* the helpers spin while they wait, holding their HVX contexts: with more pool threads than the cDSP's 4 HVX contexts one
   * of them could wait for a context forever (a 6-thread pool hung the Q8B's cDSP) */
  if (g_pool_size() < 2 || g_pool_size() > 4) { __hmx_q4_gemm1(C, A, codes, sc, M, K, N); return; }
  unsigned char* vt = __q4_vtcm();
  __q4_job_t* j = &__q4_job;
  const int ng = K / 128, nt = N / 32;
  j->tbl = (__fp16*)(vt + 0);
  j->OUT = (__fp16*)(vt + 2048);                         /* __Q4_B x 2 KB */
  j->ring = (__fp16*)(vt + 2048 + __Q4_B * 2048);        /* __Q4_S x 8 KB */
  j->At = (__fp16*)(vt + 262144);                        /* K/32 tiles (<= 640 KB for K = 10240) */
  j->PS = (__fp16*)(vt + 1048576);                       /* __Q4_B banks of ng partial tiles */
  j->bank_tiles = ng;
  j->C = C, j->sc = sc, j->codes = codes, j->M = M, j->N = N, j->ng = ng, j->nt = nt, j->total = nt * ng;
  j->consumed = 0;
  for (int s = 0; s < __Q4_S; s++) j->ready[s] = 0;
  for (int b = 0; b < __Q4_B; b++) j->bank_done[b] = 0;
  for (int i = 0; i < 64; i++) ((unsigned*)j->tbl)[i] = 0;
  unsigned short lv[64] __attribute__((aligned(128)));
  for (int i = 0; i < 64; i++) lv[i] = (i % 2 == 0 && i / 2 < 16) ? __q4_lut_bits[i / 2] : 0;
  j->lut = *(HVX_Vector*)lv;
  __q4_pack_a((const uint16_t*)A, M, K, (uint16_t*)j->At);
  __q4_box(codes, 2048, ng);
  __asm__ volatile("barrier" ::: "memory");
  g_pool_run(__q4_slice, (unsigned char**)j, nt * (ng + 1) + 1, __q4_consume, (unsigned char**)j);
}
#endif
#endif /* HMX_Q4_H */
      C
    end

    # sim_q4.c: `sim_q4 M K N` on hexagon-sim, the kernel against a double reference on the dequantized weights
    def self.emit_sim_q4_c
      <<~'C'
/* hexagon-sim check of __hmx_q4_gemm (hmx_q4.h) vs a double reference on the dequantized weights:
 * sim_q4 M K N   (M <= 32, K % 128 == 0, N % 32 == 0, K <= 4096). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "hmx_q4.h"
static unsigned cfg(int off) { unsigned b; __asm__ volatile("%0 = cfgbase" : "=r"(b)); b <<= 16; return *(volatile unsigned*)(b + off); }
static float h2f(uint16_t h) { __fp16 x; memcpy(&x, &h, 2); return (float)x; }
static uint16_t f2h(float f) { __fp16 x = (__fp16)f; uint16_t h; memcpy(&h, &x, 2); return h; }
static int idx(int i, int j) { return __Q4_IDX(i, j); }
unsigned char* __hmx_vtcm;
int main(int argc, char** argv) {
  int M = atoi(argv[1]), K = atoi(argv[2]), N = atoi(argv[3]);
  if (K % 128 || N % 32 || K > 4096 || M > 32) return 2;
  __hmx_vtcm = (unsigned char*)(cfg(0x38) << 16);
  unsigned r; __asm__ volatile("%0 = ssr" : "=r"(r)); r |= 1u << 26; __asm__ volatile("ssr = %0; isync" ::"r"(r));
  int ng = K / 128, kt = K / 32, nt = N / 32;
  uint16_t* A = malloc((size_t)M * K * 2);
  float* W = malloc((size_t)K * N * sizeof(float));
  float* Wd = malloc((size_t)K * N * sizeof(float));  /* the dequantized weights (s * q, fp16) */
  uint8_t* codes = malloc((size_t)nt * kt * 512);
  uint16_t* sc = aligned_alloc(128, (size_t)nt * ng * 64 * 2);  /* HVX vector loads need 128-byte alignment */
  uint16_t* C = malloc((size_t)M * N * 2);
  uint32_t seed = 7;
#define RND() (seed = seed * 1103515245u + 12345u, ((seed >> 8) & 0xFFFF) / 65535.0f * 2.f - 1.f)
  for (size_t i = 0; i < (size_t)M * K; i++) A[i] = f2h(RND());
  for (size_t i = 0; i < (size_t)K * N; i++) W[i] = RND() * 0.05f;
  /* per (group, column): s = fp16(max|W| / 7); q = clamp(round(W / s), -8, 7); Wd = fp16(s * q). W keeps q for the packing. */
  for (int g = 0; g < ng; g++)
    for (int n = 0; n < N; n++) {
      float mx = 0;
      for (int k = 128 * g; k < 128 * g + 128; k++) if (fabsf(W[(size_t)k * N + n]) > mx) mx = fabsf(W[(size_t)k * N + n]);
      uint16_t s16 = f2h(mx > 0 ? mx / 7 : 1.f);
      float s = h2f(s16);
      for (int k = 128 * g; k < 128 * g + 128; k++) {
        int q = (int)lrintf(W[(size_t)k * N + n] / s);
        if (q < -8) q = -8;
        if (q > 7) q = 7;
        Wd[(size_t)k * N + n] = h2f(f2h(q * s));
        W[(size_t)k * N + n] = (float)q;
      }
      int nb = n / 32, c = n % 32;
      for (int h = 2 * c; h < 2 * c + 2; h++) sc[((size_t)nb * ng + g) * 64 + h] = s16;
    }
  for (int nb = 0; nb < nt; nb++)
    for (int kb = 0; kb < kt; kb++) {
      int tl[1024];
      for (int k = 0; k < 32; k++)
        for (int c = 0; c < 32; c++) tl[idx(k, c)] = (int)W[(size_t)(kb * 32 + k) * N + nb * 32 + c] + 8;
      unsigned char* out = codes + ((size_t)nb * kt + kb) * 512;
      for (int j = 0; j < 512; j++) {
        int m = j / 128, b = j % 128;
        int hl = 128 * m + (b % 2 == 0 ? b / 2 : 64 + b / 2);
        out[j] = (unsigned char)((tl[hl] & 15) | ((tl[hl + 512] & 15) << 4));
      }
    }
  extern unsigned long long hexagon_sim_read_pcycles(void);
  unsigned long long c0, c1;
  c0 = hexagon_sim_read_pcycles();
  __hmx_q4_gemm((__fp16*)C, (const __fp16*)A, codes, (const __fp16*)sc, M, K, N);
  c1 = hexagon_sim_read_pcycles();
  double maxe = 0, maxr = 0; int bad = 0;
  for (int i = 0; i < M; i++)
    for (int j = 0; j < N; j++) {
      double s = 0;
      for (int k = 0; k < K; k++) s += (double)h2f(A[(size_t)i * K + k]) * Wd[(size_t)k * N + j];
      double got = h2f(C[(size_t)i * N + j]), e = fabs(got - s), tol = fabs(s) / 512 + 2e-3;
      if (e > maxe) maxe = e;
      if (fabs(s) > maxr) maxr = fabs(s);
      if (e > tol) { if (bad < 4) printf("bad %d,%d got %g want %g\n", i, j, got, s); bad++; }
    }
  printf("hmx_q4 %dx%dx%d: max abs err %.3g (max |ref| %.3g), %d beyond tolerance (pcycle counter %llu)\n", M, K, N, maxe,
         maxr, bad, c1 - c0);
  return bad ? 3 : 0;
}
      C
    end

    # hmx_q4.h and sim_q4.c into dir (the sim program includes "hmx_q4.h")
    def self.write_sim(dir)
      File.write(File.join(dir, "hmx_q4.h"), emit_hmx_q4_h)
      File.write(File.join(dir, "sim_q4.c"), emit_sim_q4_c)
    end
  end
end
