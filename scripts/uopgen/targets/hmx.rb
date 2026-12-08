# frozen_string_literal: true
# Hexagon V68+/V69+ HMX tensor core & qfloat math C emitters in Ruby.
#
# Ports the HMX fp16/int8 WMMA tile-op emitters and V68+ qfloat (qf32)
# multiply/transcendental helpers from onnxsim/tinygrad's
# tinygrad/runtime/ops_dsp.py with zero Python/tinygrad dependency.
module UopGen
  module HMX
    class Error < StandardError; end

    QF_EXP2_C = [
      1.53592089e-4, 1.33926270e-3, 9.61838476e-3,
      5.55034727e-2, 2.40226448e-1, 6.93147182e-1, 1.0
    ].freeze

    HMX_REF_CONV = <<~'C'
      /* bit-level fp16 <-> double (freestanding qemu link has no __extendhfsf2/__truncdfhf2) */
      static inline double __hmx_h2d(unsigned short h) {
        int e = (h >> 10) & 31, f = h & 1023; double v = e ? (double)(f | 1024) : (double)f;
        for (int i = 0; i < (e ? e : 1); i++) v *= 2.0;
        v /= 33554432.0;  /* 2^25 = 2^(15 + 10) */
        return (h & 0x8000) ? -v : v;
      }
      static inline unsigned short __hmx_d2h(double x) {  /* round to nearest even, saturate to inf */
        unsigned short sgn = x < 0 ? 0x8000 : 0; if (x < 0) x = -x;
        if (x >= 65520.0) return sgn | 0x7c00;
        int e = 15; double m = x;
        if (m >= 2048.0 / 1024.0 * 1.0) { while (m >= 2.0 && e < 30) { m /= 2.0; e++; } } else { while (m < 1.0 && e > 1) { m *= 2.0; e--; } }
        if (m < 1.0) e = 0;  /* subnormal: m = x / 2^-14 */
        double q = m * 1024.0; long r = (long)q; double fr = q - (double)r;
        if (fr > 0.5 || (fr == 0.5 && (r & 1))) r++;
        if (e == 0) return sgn | (unsigned short)r;  /* r == 1024 rounds up into the smallest normal, same bits */
        if (r == 2048) { r = 1024; e++; if (e >= 31) return sgn | 0x7c00; }
        return sgn | (unsigned short)((e << 10) | (r - 1024));
      }
    C

    def self.hmx_idx(i, j)
      64 * (i / 2) + 2 * j + (i % 2)
    end

    def self.fp16_to_f64(h)
      e = (h >> 10) & 31
      f = h & 1023
      v = e.zero? ? f.to_f : (f | 1024).to_f
      exp = e.zero? ? 1 : e
      v *= (2.0**exp) / 33_554_432.0
      (h & 0x8000).zero? ? v : -v
    end

    def self.f64_to_fp16(x)
      sgn = x < 0 ? 0x8000 : 0
      x = -x if x < 0
      return sgn | 0x7c00 if x >= 65_520.0

      e = 15
      m = x
      if m >= 2.0
        while m >= 2.0 && e < 30
          m /= 2.0
          e += 1
        end
      else
        while m < 1.0 && e > 1
          m *= 2.0
          e -= 1
        end
      end
      e = 0 if m < 1.0
      q = m * 1024.0
      r = q.to_i
      fr = q - r.to_f
      r += 1 if fr > 0.5 || (fr == 0.5 && (r & 1) == 1)
      return sgn | r if e.zero?

      if r == 2048
        r = 1024
        e += 1
        return sgn | 0x7c00 if e >= 31
      end
      sgn | ((e << 10) | (r - 1024))
    end

    # Reference 32x32 fp16 tile WMMA: D = rne_fp16(C + A.B) in HMX_IDX layout.
    def self.hmx_fp16_wmma_ref(a, b, c)
      raise Error, "expected 1024-element tiles" unless a.size == 1024 && b.size == 1024 && c.size == 1024

      d = Array.new(1024, 0)
      32.times do |m|
        32.times do |n|
          s = fp16_to_f64(c[hmx_idx(m, n)])
          32.times { |k| s += fp16_to_f64(a[hmx_idx(m, k)]) * fp16_to_f64(b[hmx_idx(k, n)]) }
          d[hmx_idx(m, n)] = f64_to_fp16(s)
        end
      end
      d
    end

    # Reference 64x32 int8 ":cm" tile WMMA: D = C + A.B (A u8 64x32 row-major, B s8 32x32 W-layout, C/D i32).
    def self.hmx_i8_wmma_ref(a, b, c)
      raise Error, "expected 2048/1024/2048-element tiles" unless a.size == 2048 && b.size == 1024 && c.size == 2048

      d = c.dup
      64.times do |m|
        32.times do |n|
          s = d[32 * m + n]
          32.times do |k|
            av = a[32 * m + k] & 0xff
            bv = b[128 * (k / 4) + 4 * n + (k % 4)]
            bv -= 256 if bv >= 128
            s += av * bv
          end
          d[32 * m + n] = s
        end
      end
      d
    end

    def self.emit_hmx_fp16_wmma_c(name: "hmx_wmma_f16", vt: "nfc_vhf1024")
      <<~C
        #ifndef HMX_IDX
        #define HMX_IDX(i, j) (64 * ((i) / 2) + 2 * (j) + ((i) % 2))
        #endif
        #ifdef HMX_REF
        #{HMX_REF_CONV}static inline #{vt} __#{name}(#{vt} a, #{vt} b, #{vt} c) {
          unsigned short A[1024], B[1024], C[1024], D[1024];
          __builtin_memcpy(A, &a, 2048); __builtin_memcpy(B, &b, 2048); __builtin_memcpy(C, &c, 2048);
          for (int m = 0; m < 32; m++) for (int n = 0; n < 32; n++) {
            double s = __hmx_h2d(C[HMX_IDX(m, n)]);
            for (int k = 0; k < 32; k++) s += __hmx_h2d(A[HMX_IDX(m, k)]) * __hmx_h2d(B[HMX_IDX(k, n)]);
            D[HMX_IDX(m, n)] = __hmx_d2h(s);
          }
          #{vt} d; __builtin_memcpy(&d, D, 2048); return d;
        }
        #else
        extern unsigned char* __hmx_vtcm;
        extern unsigned int __hmx_gen;  /* bumped by the runtime whenever __hmx_vtcm is (re)acquired */
        static inline #{vt} __#{name}(#{vt} a, #{vt} b, #{vt} c) {
          unsigned short* v = (unsigned short*)__hmx_vtcm;  /* act [C, A] | weight [I, B] | out | table */
          static unsigned int init = 0;
          if (init != __hmx_gen) {
            for (int i = 0; i < 1024; i++) v[2048 + i] = 0;
            for (int k = 0; k < 32; k++) v[2048 + HMX_IDX(k, k)] = 0x3c00;  /* fp16 1.0 */
            for (int j = 0; j < 64; j++) ((unsigned int*)(v + 5120))[j] = 0;  /* zero bias */
            init = __hmx_gen;
          }
          *(#{vt}*)v = c; *(#{vt}*)(v + 1024) = a; *(#{vt}*)(v + 3072) = b;
          __asm__ volatile("bias = mxmem(%0)" :: "r"(v + 5120) : "memory");
          __asm__ volatile("{ activation.hf = mxmem(%0,%1):deep\\n weight.hf = mxmem(%2,%3) }" :: "r"(v), "r"(4095), "r"(v + 2048), "r"(4095) : "memory");
          __asm__ volatile("mxmem(%0,%1):after.hf = acc" :: "r"(v + 4096), "r"(0) : "memory");
          return *(#{vt}*)(v + 4096);
        }
        #endif
      C
    end

    def self.emit_hmx_i8_wmma_c(name: "hmx_wmma_i8", vt_a: "nfc_vu8_2048", vt_b: "nfc_vi8_1024", vt_c: "nfc_vi32_2048")
      <<~C
        #pragma clang diagnostic ignored "-Wunused-variable"
        #ifdef HMX_REF
        static inline #{vt_c} __#{name}(#{vt_a} a, #{vt_b} b, #{vt_c} c) {
          unsigned char A[2048]; signed char B[1024]; int C[2048];
          __builtin_memcpy(A, &a, 2048); __builtin_memcpy(B, &b, 1024); __builtin_memcpy(C, &c, 8192);
          for (int m = 0; m < 64; m++) for (int n = 0; n < 32; n++) {
            int s = C[32 * m + n];
            for (int k = 0; k < 32; k++) s += (int)A[32 * m + k] * (int)B[128 * (k / 4) + 4 * n + k % 4];
            C[32 * m + n] = s;
          }
          #{vt_c} d; __builtin_memcpy(&d, C, 8192); return d;
        }
        #else
        extern unsigned char* __hmx_vtcm;
        static inline #{vt_c} __#{name}(#{vt_a} a, #{vt_b} b, #{vt_c} c) {
          unsigned char* v = __hmx_vtcm;  /* act @0 | weight @2K | table x4 @4K (256-byte aligned, 64-bit words) | planes @8K */
          unsigned int* t = (unsigned int*)(v + 4096);
          static const unsigned short sc[4] = {0x6000, 0x4000, 0x2000, 0x0800};
          for (int p = 0; p < 4; p++) for (int j = 0; j < 32; j++) { t[64 * p + j] = sc[p]; t[64 * p + 32 + j] = 0; }
          *(#{vt_a}*)v = a; *(#{vt_b}*)(v + 2048) = b;
          __asm__ volatile("{{ activation.ub = mxmem(%0,%1):cm\\n weight.b = mxmem(%2,%3) }}" :: "r"(v), "r"(0x7ff), "r"(v + 2048), "r"(0x3ff) : "memory");
          for (int p = 0; p < 4; p++) {
            __asm__ volatile("bias = mxmem2(%0)" :: "r"(t + 64 * p) : "memory");
            if (p < 3) __asm__ volatile("mxmem(%0,%1):after:retain:cm.ub = acc" :: "r"(v + 8192 + 2048 * p), "r"(0) : "memory");
            else __asm__ volatile("mxmem(%0,%1):after:cm.ub = acc" :: "r"(v + 8192 + 2048 * p), "r"(0) : "memory");
          }
          const unsigned char* P = v + 8192;
          int D[2048] __attribute__((aligned(128)));
          for (int i = 0; i < 2048; i++) D[i] = (int)((unsigned)P[i] | (unsigned)P[2048 + i] << 8 | (unsigned)P[4096 + i] << 16 | (unsigned)P[6144 + i] << 24);
          return *(#{vt_c}*)D + c;
        }
        #endif
      C
    end

    def self.lanes(lo, n)
      (lo...(lo + n)).map(&:to_s).join(",")
    end

    # Emits V68+ qfloat computed-x-computed multiply helpers (__hvx_mulsf + __hvx_mul_f<N>).
    def self.emit_qfloat_mul_helpers(widths, vtype: ->(n) { "float#{n}" })
      widths = widths.uniq.sort
      return [] if widths.empty?

      widths.each do |n|
        raise Error, "qfloat vector width #{n} must be a positive multiple of 32" if n < 32 || (n % 32) != 0
      end
      out = [
        "typedef float __hvx_f __attribute__((ext_vector_type(32)));",
        'static inline __hvx_f __hvx_mulsf(__hvx_f a, __hvx_f b) { __asm__("" : "+v"(a)); __asm__("" : "+v"(b)); return a*b; }'
      ]
      widths.each do |n|
        t = vtype.call(n)
        k = n / 32
        parts = (0...k).map do |i|
          a_s = k == 1 ? "a" : "__builtin_shufflevector(a, a, #{lanes(32 * i, 32)})"
          b_s = k == 1 ? "b" : "__builtin_shufflevector(b, b, #{lanes(32 * i, 32)})"
          "__hvx_mulsf(#{a_s}, #{b_s})"
        end
        while parts.size > 1
          w = 32 * (k / parts.size)
          parts = (0...parts.size).step(2).map do |j|
            "__builtin_shufflevector(#{parts[j]}, #{parts[j + 1]}, #{lanes(0, 2 * w)})"
          end
        end
        out << "static inline #{t} __hvx_mul_f#{n}(#{t} a, #{t} b) { return (#{t})#{parts[0]}; }"
      end
      out
    end

    # Emits V68+ qfloat exp2 / reciprocal / sqrt helpers (__TG_EXP2 / __TG_RECIP / __TG_SQRT).
    # `uses` is an Array of [op_sym, width] pairs where op_sym is :exp2, :recip, or :sqrt.
    def self.emit_qfloat_math_helpers(uses, vtype: ->(n) { "float#{n}" })
      return [] if uses.empty?

      poly_vec = QF_EXP2_C[1..].map { |c| " p = __hvx_mulsf(p, f) + #{c}f;" }.join.split(";", 2)[1]
      poly_sca = QF_EXP2_C[1..].map { |c| " p = p * f + #{c}f;" }.join
      out = [
        "typedef float __hvx_f __attribute__((ext_vector_type(32)));",
        "typedef int __hvx_i __attribute__((ext_vector_type(32)));",
        'static inline __hvx_f __hvx_mulsf(__hvx_f a, __hvx_f b) { __asm__("" : "+v"(a)); __asm__("" : "+v"(b)); return a*b; }',
        "static inline __hvx_f __tg_exp2_v(__hvx_f x) {" \
        " x = __builtin_elementwise_min(__builtin_elementwise_max(x, (__hvx_f)(-126.0f)), (__hvx_f)(126.0f));" \
        " __hvx_f r = x + 12582912.0f; __asm__(\"\" : \"+v\"(r));" \
        " __hvx_i n = __builtin_bit_cast(__hvx_i, r) - 0x4B400000; __hvx_f f = x - (r - 12582912.0f);" \
        " __hvx_f p = #{QF_EXP2_C[0]}f * f + #{QF_EXP2_C[1]}f;#{poly_vec}" \
        " __asm__(\"\" : \"+v\"(p)); return __builtin_bit_cast(__hvx_f, __builtin_bit_cast(__hvx_i, p) + (n << 23)); }",
        "static inline __hvx_f __tg_recip_v(__hvx_f x) {" \
        " __hvx_f y = __builtin_bit_cast(__hvx_f, 0x7EF311C7 - __builtin_bit_cast(__hvx_i, x));" \
        " for (int k = 0; k < 3; k++) y = __hvx_mulsf(y, 2.0f - __hvx_mulsf(x, y)); return y; }",
        "static inline float __tg_exp2_s(float x) {" \
        " x = x < -126.0f ? -126.0f : (x > 126.0f ? 126.0f : x); float r = x + 12582912.0f; int n; __builtin_memcpy(&n, &r, 4);" \
        " n -= 0x4B400000; float f = x - (r - 12582912.0f), p = #{QF_EXP2_C[0]}f;#{poly_sca}" \
        " int b; __builtin_memcpy(&b, &p, 4); b += n << 23; __builtin_memcpy(&p, &b, 4); return p; }",
        "static inline float __tg_recip_s(float x) {" \
        " int b; __builtin_memcpy(&b, &x, 4); b = 0x7EF311C7 - b; float y; __builtin_memcpy(&y, &b, 4);" \
        " for (int k = 0; k < 3; k++) y = y * (2.0f - x * y); return y; }",
        "static inline __hvx_f __tg_sqrt_v(__hvx_f x) {" \
        " __hvx_f y = __builtin_bit_cast(__hvx_f, 0x5F3759DF - (__builtin_bit_cast(__hvx_i, x) >> 1)), h = __hvx_mulsf(x, (__hvx_f)(0.5f));" \
        " for (int k = 0; k < 3; k++) y = __hvx_mulsf(y, 1.5f - __hvx_mulsf(h, __hvx_mulsf(y, y))); return __hvx_mulsf(x, y); }",
        "static inline float __tg_sqrt_s(float x) {" \
        " int b; __builtin_memcpy(&b, &x, 4); b = 0x5F3759DF - (b >> 1); float y; __builtin_memcpy(&y, &b, 4);" \
        " for (int k = 0; k < 3; k++) y = y * (1.5f - 0.5f * x * y * y); return x * y; }"
      ]
      %i[exp2 recip sqrt].each do |op|
        widths = uses.select { |o, _| o == op }.map(&:last).uniq.sort
        next if widths.empty?

        assoc = []
        widths.each do |n|
          if n == 1
            assoc << "float: __tg_#{op}_s"
            next
          end
          t = vtype.call(n)
          if (n % 32).zero?
            k = n / 32
            parts = (0...k).map do |i|
              x_s = k == 1 ? "x" : "__builtin_shufflevector(x, x, #{lanes(32 * i, 32)})"
              "__tg_#{op}_v(#{x_s})"
            end
            while parts.size > 1
              w = 32 * (k / parts.size)
              parts = (0...parts.size).step(2).map do |j|
                "__builtin_shufflevector(#{parts[j]}, #{parts[j + 1]}, #{lanes(0, 2 * w)})"
              end
            end
            out << "static inline #{t} __tg_#{op}_f#{n}(#{t} x) { return (#{t})#{parts[0]}; }"
          else
            out << "static inline #{t} __tg_#{op}_f#{n}(#{t} x) { #{t} y; for (int i = 0; i < #{n}; i++) y[i] = __tg_#{op}_s(x[i]); return y; }"
          end
          assoc << "#{t}: __tg_#{op}_f#{n}"
        end
        out << "#define __TG_#{op.to_s.upcase}(...) _Generic((__VA_ARGS__), #{assoc.join(', ')})(__VA_ARGS__)"
      end
      out
    end
  end
end
