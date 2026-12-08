# frozen_string_literal: true
# Hexagon HVX RPN TopK, Proposal Decode, and u8 RoiAlign primitives in Ruby.
#
# Ports key freestanding primitives from onnxsim/tinygrad's
# test/external/dsp/hand/{rpn/topk_kernel.h, rpn/pd_kernel.h, roialign/roialign_u8_kernel.h}.
module UopGen
  module HexagonRPN
    class Error < StandardError; end

    RU8_WBITS = 14
    RU8_ONE = 1 << RU8_WBITS
    RU8_PRESHIFT = 7

    def self.f32_round(v)
      [v.to_f].pack("e").unpack1("e")
    end

    # Monotone fp32 -> uint32 sort key (-0.0 canonicalized to +0.0, matching tk_key).
    def self.tk_key(f)
      u = [f.to_f].pack("e").unpack1("V")
      u = 0 if u == 0x8000_0000
      (u & 0x8000_0000) != 0 ? ((~u) & 0xffff_ffff) : (u | 0x8000_0000)
    end

    # ORT-exact 1-D TopK (largest=1, sorted=1, ties by lower index).
    def self.topk_ref(vals, k)
      raise Error, "k out of range" if k < 0 || k > vals.size

      pairs = vals.each_with_index.map { |v, i| [tk_key(v), i, f32_round(v)] }
      pairs.sort_by! { |key, idx, _| [-key, idx] }
      top = pairs[0, k]
      { values: top.map { |e| e[2] }, indices: top.map { |e| e[1] } }
    end

    def self.pd_rint(x)
      m = 12_582_912.0
      f32_round(f32_round(x.to_f + m) - m)
    end

    def self.pd_qdq(x, s, z)
      q = (pd_rint(f32_round(x.to_f / s.to_f)) + z.to_f).clamp(0.0, 255.0)
      f32_round((q - z.to_f) * s.to_f)
    end

    # Builds the 256-entry double-QDQ delta LUT (pd_prepare in pd_kernel.h).
    def self.pd_build_lut(bb_s:, bb_z:, s1:, z1:, s2:, z2:)
      (0...256).map do |q|
        dq = f32_round((q - bb_z).to_f * bb_s.to_f)
        pd_qdq(pd_qdq(dq, s1, z1), s2, z2)
      end
    end

    # Fixed-point requantization multiplier & shift for u8 RoiAlign (ru8_requant_params).
    def self.ru8_requant_params(s_in, s_out, count)
      raise Error, "s_in, s_out, count must be positive" unless s_in > 0 && s_out > 0 && count > 0

      m = s_in.to_f / (count.to_f * RU8_ONE.to_f * s_out.to_f) * (1 << RU8_PRESHIFT).to_f
      sh = 0
      lim = 2_147_483_647.0 / (((4 * 255 * RU8_ONE) >> RU8_PRESHIFT) + 1).to_f
      while m * 2.0 < lim && sh < 60
        m *= 2.0
        sh += 1
      end
      { mult: (m + 0.5).to_i, shift: sh }
    end

    def self.emit_topk_primitives_h
      <<~'C'
        #ifndef TOPK_PRIMITIVES_H
        #define TOPK_PRIMITIVES_H
        #include <stdint.h>
        #include <string.h>

        typedef uint32_t tk_u32x32 __attribute__((vector_size(128)));
        typedef int32_t tk_i32x32 __attribute__((vector_size(128)));

        static inline uint32_t tk_key(float f) {
          uint32_t u;
          memcpy(&u, &f, 4);
          if (u == 0x80000000u) u = 0;
          return (u & 0x80000000u) ? ~u : (u | 0x80000000u);
        }

        static int tk_radix_desc(uint32_t* a, uint32_t* b, uint32_t* ta, uint32_t* tb, int m) {
          int where = 0;
          for (int sh = 0; sh < 32; sh += 8) {
            uint32_t cnt[256];
            memset(cnt, 0, sizeof cnt);
            for (int i = 0; i < m; i++) cnt[((~a[i]) >> sh) & 255]++;
            int single = 0;
            for (int d = 0; d < 256; d++) if (cnt[d] == (uint32_t)m) { single = 1; break; }
            if (single) continue;
            uint32_t pos = 0;
            for (int d = 0; d < 256; d++) { uint32_t c = cnt[d]; cnt[d] = pos; pos += c; }
            for (int i = 0; i < m; i++) {
              uint32_t p = cnt[((~a[i]) >> sh) & 255]++;
              ta[p] = a[i];
              tb[p] = b[i];
            }
            uint32_t* s;
            s = a; a = ta; ta = s;
            s = b; b = tb; tb = s;
            where ^= 1;
          }
          return where;
        }
        #endif
      C
    end

    def self.emit_pd_primitives_h
      <<~'C'
        #ifndef PD_PRIMITIVES_H
        #define PD_PRIMITIVES_H
        #include <stdint.h>

        static inline float pd_rint(float x) {
          const float m = 12582912.0f;
          float t = x + m;
          return t - m;
        }
        static inline float pd_clampq(float q) { return q < 0.0f ? 0.0f : (q > 255.0f ? 255.0f : q); }
        static inline float pd_qdq(float x, float s, int32_t z) {
          float q = pd_clampq(pd_rint(x / s) + (float)z);
          return (q - (float)z) * s;
        }
        static inline float pd_qdq_fast(float x, float s, float inv, int32_t z) {
          float t = x * inv, n = pd_rint(t), d = t - n;
          d = d < 0.0f ? -d : d;
          if (d > 0.499f) n = pd_rint(x / s);
          float q = pd_clampq(n + (float)z);
          return (q - (float)z) * s;
        }
        static inline float pd_expf(float x) {
          if (x > 88.0f) x = 88.0f;
          if (x < -87.0f) return 0.0f;
          float n = pd_rint(x * 1.44269504088896341f);
          float r = x - n * 0.693359375f;
          r = r - n * -2.12194440e-4f;
          float p = 1.9875691500e-4f;
          p = p * r + 1.3981999507e-3f;
          p = p * r + 8.3334519073e-3f;
          p = p * r + 4.1665795894e-2f;
          p = p * r + 1.6666665459e-1f;
          p = p * r + 5.0000001201e-1f;
          p = p * r * r + r + 1.0f;
          union { float f; int32_t i; } s;
          s.i = ((int32_t)n + 127) << 23;
          return p * s.f;
        }
        #endif
      C
    end

    def self.emit_roialign_u8_primitives_h
      <<~'C'
        #ifndef ROIALIGN_U8_PRIMITIVES_H
        #define ROIALIGN_U8_PRIMITIVES_H
        #include <stdint.h>

        #define RU8_WBITS 14
        #define RU8_ONE (1 << RU8_WBITS)
        #define RU8_PRESHIFT 7

        static inline void ru8_requant_params(float s_in, float s_out, int count, int32_t* mult, int32_t* shift) {
          double M = (double)s_in / ((double)count * (double)RU8_ONE * (double)s_out) * (double)(1 << RU8_PRESHIFT);
          int sh = 0;
          const double lim = 2147483647.0 / (double)((4L * 255L * RU8_ONE >> RU8_PRESHIFT) + 1);
          while (M * 2.0 < lim && sh < 60) { M *= 2.0; sh++; }
          *mult = (int32_t)(M + 0.5);
          *shift = sh;
        }

        typedef struct { int valid, lo, hi; float l, h; } ru8_axis_t;

        static inline void ru8_axis(float v, int n, ru8_axis_t* a) {
          if (v < -1.0f || v > (float)n) { a->valid = 0; return; }
          if (v <= 0.0f) v = 0.0f;
          int lo = (int)v, hi;
          if (lo >= n - 1) { hi = lo = n - 1; v = (float)lo; } else { hi = lo + 1; }
          a->valid = 1; a->lo = lo; a->hi = hi;
          a->l = v - (float)lo; a->h = 1.0f - a->l;
        }

        static inline void ru8_weights(const ru8_axis_t* y, const ru8_axis_t* x, int32_t w[4]) {
          const float f1 = y->h * x->h, f2 = y->h * x->l, f3 = y->l * x->h;
          w[0] = (int32_t)(f1 * (float)RU8_ONE + 0.5f);
          w[1] = (int32_t)(f2 * (float)RU8_ONE + 0.5f);
          w[2] = (int32_t)(f3 * (float)RU8_ONE + 0.5f);
          w[3] = RU8_ONE - w[0] - w[1] - w[2];
        }
        #endif
      C
    end
  end
end
