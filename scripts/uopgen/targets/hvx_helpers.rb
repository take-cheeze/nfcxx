# frozen_string_literal: true
# The C helpers the tinygrad fork's DSP renderer puts in front of a generated Hexagon kernel, in Ruby (docs/notes/uop-hvx-helpers.md):
# qfloat (v68+) arithmetic and transcendentals that stay in HVX registers, the hf exp2, vector compares and truncation, the 32 x 32
# transpose network, strided gathers, l2fetch boxes, the HMX tile ops and accumulator, and the hand kernels' call helpers.
#
# Ports tinygrad/runtime/ops_dsp.py of onnxsim/tinygrad (branch q8b-qwen3-hmx-q4-threads, be988c8ef) at its defaults for v68+
# (HVX_QFLOAT, HVX_QF_MATH, HVX_QF_BAR_VOR, HVX_HF_EXP2=1): the emitters that are functions of what a kernel uses (widths, ops,
# types) as Ruby functions of those, the fixed helpers verbatim, and the order render_kernel puts them in (prelude). The renderer
# itself (which UOps take which helper) stays in the fork.
module UopGen
  module HVXHelpers
    class Error < StandardError; end

    QF_EXP2_C = [1.53592089e-4, 1.33926270e-3, 9.61838476e-3, 5.55034727e-2, 2.40226448e-1, 6.93147182e-1, 1.0].freeze

    # a float as Python's str(float) writes it (the polynomial coefficients go into the C source that way)
    def self.pyfloat(x) = x.to_f.to_s.sub(/\.0e/, "e")

    def self.hvx_chunkable?(n) = (n % 32).zero? || (16 <= n && n <= 128)

    # call(*chunks) per 32-lane HVX register of n-lane vectors args -> an n-lane expression in registers; n not a multiple of 32 is
    # widened to 64 / 128 lanes by repeating valid lanes and shuffled back down
    def self.hvx_chunked(n, args, &call)
      m = (n % 32).zero? ? n : n <= 32 ? 32 : n <= 64 ? 64 : 128
      chunk = lambda do |a, i|
        next a if m == 32 && n == 32
        "__builtin_shufflevector(#{a}, #{a}, #{(32 * i...32 * i + 32).map { |j| j < n ? j : j % n }.join(",")})"
      end
      parts = (0...m / 32).map { |i| call.call(*args.map { |a| chunk.(a, i) }) }
      while parts.size > 1
        w = 32 * (m / 32 / parts.size)
        parts = (0...parts.size).step(2).map { |j| "__builtin_shufflevector(#{parts[j]}, #{parts[j + 1]}, #{(0...2 * w).to_a.join(",")})" }
      end
      return parts[0] if m == n
      "({ __auto_type _w = #{parts[0]}; __builtin_shufflevector(_w, _w, #{(0...n).to_a.join(",")}); })"
    end

    # the barrier that makes a computed (qf32) value IEEE sf: an integer identity on its bits (vor x, x), which the scheduler
    # can interleave; bar_vor: false gives the older empty-asm barrier
    def self.qf_bar(x, bar_vor: true) = bar_vor ? "#{x} = __hvx_bar(#{x});" : "__asm__(\"\" : \"+v\"(#{x}));"

    def self.qf_mulsf(bar_vor: true)
      bar = if bar_vor
              ["typedef int __hvx_i __attribute__((ext_vector_type(32)));",
               "static inline __hvx_f __hvx_bar(__hvx_f a) { __hvx_i b = __builtin_bit_cast(__hvx_i, a); " \
               "return __builtin_bit_cast(__hvx_f, (__hvx_i)__builtin_HEXAGON_V6_vor_128B(b, b)); }"]
            else
              []
            end
      [*bar, "static inline __hvx_f __hvx_mulsf(__hvx_f a, __hvx_f b) { #{qf_bar("a", bar_vor:)} #{qf_bar("b", bar_vor:)} return a*b; }"]
    end

    # qf32 x qf32 multiplies of the given widths (__hvx_mul_f<n>) through IEEE sf
    def self.qf_helpers(widths, vtype: ->(n) { "float#{n}" }, bar_vor: true)
      widths = widths.uniq.sort
      return [] if widths.empty?
      out = ["typedef float __hvx_f __attribute__((ext_vector_type(32)));", *qf_mulsf(bar_vor:)]
      widths.each do |n|
        t = vtype.(n)
        out << "static inline #{t} __hvx_mul_f#{n}(#{t} a, #{t} b) { return (#{t})#{hvx_chunked(n, %w[a b]) { |a, b| "__hvx_mulsf(#{a}, #{b})" }}; }"
      end
      out
    end

    # exp2 / reciprocal / sqrt / log2 in qf32 vectors (and their scalar forms): uses maps :exp2, :recip, :sqrt, :log2 to the
    # widths used (1 = scalar); each op gets __TG_<OP>(x), a _Generic over the widths
    def self.qf_math_helpers(uses, vtype: ->(n) { "float#{n}" }, bar_vor: true)
      uses = uses.transform_values { |ws| ws.uniq.sort }.reject { |_, ws| ws.empty? }
      return [] if uses.empty?
      c = QF_EXP2_C.map { |x| pyfloat(x) }
      poly = c[1..].map { |x| " p = __hvx_mulsf(p, f) + #{x}f;" }.join
      out = ["typedef float __hvx_f __attribute__((ext_vector_type(32)));",
             "typedef int __hvx_i __attribute__((ext_vector_type(32)));", *qf_mulsf(bar_vor:),
             "static inline __hvx_f __tg_exp2_v(__hvx_f x) { " \
             "x = __builtin_elementwise_min(__builtin_elementwise_max(x, (__hvx_f)(-126.0f)), (__hvx_f)(126.0f)); " \
             "__hvx_f r = x + 12582912.0f; #{qf_bar("r", bar_vor:)} " \
             "__hvx_i n = __builtin_bit_cast(__hvx_i, r) - 0x4B400000; __hvx_f f = x - (r - 12582912.0f); " \
             "__hvx_f p = #{c[0]}f * f + #{c[1]}f;" + poly.split(";", 2)[1] +
             " #{qf_bar("p", bar_vor:)} return __builtin_bit_cast(__hvx_f, __builtin_bit_cast(__hvx_i, p) + (n << 23)); }",
             "static inline __hvx_f __tg_recip_v(__hvx_f x) { " \
             "__hvx_f y = __builtin_bit_cast(__hvx_f, 0x7EF311C7 - __builtin_bit_cast(__hvx_i, x)); " \
             "for (int k = 0; k < 3; k++) y = __hvx_mulsf(y, 2.0f - __hvx_mulsf(x, y)); return y; }",
             "static inline float __tg_exp2_s(float x) { " \
             "x = x < -126.0f ? -126.0f : (x > 126.0f ? 126.0f : x); float r = x + 12582912.0f; int n; __builtin_memcpy(&n, &r, 4); " \
             "n -= 0x4B400000; float f = x - (r - 12582912.0f), p = #{c[0]}f;" + c[1..].map { |x| " p = p * f + #{x}f;" }.join +
             " int b; __builtin_memcpy(&b, &p, 4); b += n << 23; __builtin_memcpy(&p, &b, 4); return p; }",
             "static inline float __tg_recip_s(float x) { " \
             "int b; __builtin_memcpy(&b, &x, 4); b = 0x7EF311C7 - b; float y; __builtin_memcpy(&y, &b, 4); " \
             "for (int k = 0; k < 3; k++) y = y * (2.0f - x * y); return y; }",
             "static inline __hvx_f __tg_sqrt_v(__hvx_f x) { " \
             "__hvx_f y = __builtin_bit_cast(__hvx_f, 0x5F3759DF - (__builtin_bit_cast(__hvx_i, x) >> 1)), h = __hvx_mulsf(x, (__hvx_f)(0.5f)); " \
             "for (int k = 0; k < 3; k++) y = __hvx_mulsf(y, 1.5f - __hvx_mulsf(h, __hvx_mulsf(y, y))); return __hvx_mulsf(x, y); }",
             "static inline float __tg_sqrt_s(float x) { " \
             "int b; __builtin_memcpy(&b, &x, 4); b = 0x5F3759DF - (b >> 1); float y; __builtin_memcpy(&y, &b, 4); " \
             "for (int k = 0; k < 3; k++) y = y * (1.5f - 0.5f * x * y * y); return x * y; }",
             QF_LOG2_V, QF_LOG2_S]
      %i[exp2 recip sqrt log2].each do |name|
        ws = uses.fetch(name, [])
        next if ws.empty?
        assoc = ws.map do |n|
          next "float: __tg_#{name}_s" if n == 1
          t = vtype.(n)
          out << if hvx_chunkable?(n)
                   "static inline #{t} __tg_#{name}_f#{n}(#{t} x) { return (#{t})#{hvx_chunked(n, ["x"]) { |ch| "__tg_#{name}_v(#{ch})" }}; }"
                 else
                   "static inline #{t} __tg_#{name}_f#{n}(#{t} x) { #{t} y; for (int i = 0; i < #{n}; i++) y[i] = __tg_#{name}_s(x[i]); return y; }"
                 end
          "#{t}: __tg_#{name}_f#{n}"
        end
        out << "#define __TG_#{name.upcase}(...) _Generic((__VA_ARGS__), #{assoc.join(", ")})(__VA_ARGS__)"
      end
      out
    end

    # half exp2 over 64-lane-multiple vectors in qf16 (qf16: true, the default HVX_HF_EXP2=1) or through hf (false): __tg_exp2_h<n>
    def self.hf_exp2_helpers(widths, vtype: ->(n) { "__fp16#{n}" }, qf16: true)
      widths = widths.uniq.sort
      return [] if widths.empty?
      out = [qf16 ? HF_EXP2_QF16 : HF_EXP2]
      widths.each do |n|
        t, k = vtype.(n), n / 64
        lanes = (0...k).map { |j| (64 * j...64 * j + 64).to_a.join(",") }
        parts = (0...k).map { |j| "__tg_exp2_h(#{k == 1 ? "x" : "__builtin_shufflevector(x, x, #{lanes[j]})"})" }
        while parts.size > 1
          w = 64 * (k / parts.size)
          parts = (0...parts.size).step(2).map { |j| "__builtin_shufflevector(#{parts[j]}, #{parts[j + 1]}, #{(0...2 * w).to_a.join(",")})" }
        end
        out << "static inline #{t} __tg_exp2_h#{n}(#{t} x) { return (#{t})#{parts[0]}; }"
      end
      out
    end

    # mask lanes for vector compares (mask_widths) and exact float truncation / float -> int (float_widths)
    def self.cmp_helpers(mask_widths, float_widths)
      fw = float_widths.uniq.sort
      out = []
      (mask_widths | fw).uniq.sort.each do |n|
        out << "typedef int __hvx_m#{n} __attribute__((ext_vector_type(#{n})));"
        out << "typedef unsigned int __hvx_um#{n} __attribute__((ext_vector_type(#{n})));"
      end
      fw.each do |n|
        m, um, f = "__hvx_m#{n}", "__hvx_um#{n}", "__hvx_fv#{n}"
        out << "typedef float #{f} __attribute__((ext_vector_type(#{n})));"
        out << "static inline #{f} __hvx_trunc#{n}(#{f} x) { #{um} u = (#{um})x; #{m} d = 150 - (#{m})((u >> 23) & 255u); " \
               "#{m} sh = __builtin_elementwise_min(__builtin_elementwise_max(d, (#{m})0), (#{m})23) | ((d > 23) & 31); " \
               "return (#{f})(u & ~(((#{um})1 << (#{um})sh) - 1u)); }"
        out << "static inline #{m} __hvx_f2i#{n}(#{f} x) { #{um} u = (#{um})x; #{m} e = (#{m})((u >> 23) & 255u) - 150; " \
               "#{m} r = (#{m})((u & 0x7fffffu) | 0x800000u); " \
               "r = (r >> __builtin_elementwise_min(__builtin_elementwise_max(-e, (#{m})0), (#{m})31)) " \
               "<< __builtin_elementwise_min(__builtin_elementwise_max(e, (#{m})0), (#{m})31); " \
               "#{m} s = (#{m})u >> 31; return (r ^ s) - s; }"
      end
      out
    end

    def self.c_ident(t) = t.gsub(/\W/, "_")

    # the n x n transpose of rows r0..r{n-1} into o[0..n-1]: log2(n) butterfly stages of two shuffles per row pair, a barrier
    # per stage (else LLVM folds each output's shuffle chain back into one wide shuffle)
    def self.transpose_helper(t, n)
      lines = ["static inline void __tr#{n}_#{c_ident(t)}(#{t}* o, #{(0...n).map { |j| "#{t} r#{j}" }.join(", ")}) {"]
      b = n / 2
      while b.positive?
        lo = (0...n).map { |c| (c & b).zero? ? c : n + c - b }.join(",")
        hi = (0...n).map { |c| (c & b).zero? ? c + b : n + c }.join(",")
        n.times do |r|
          next unless (r & b).zero?
          lines << "  { #{t} a = r#{r}, c = r#{r + b}; r#{r} = __builtin_shufflevector(a, c, #{lo}); r#{r + b} = __builtin_shufflevector(a, c, #{hi}); }"
        end
        lines << "  " + (0...n).map { |j| "__asm__(\"\" : \"+v\"(r#{j}));" }.join(" ")
        b /= 2
      end
      lines << "  " + (0...n).map { |j| "o[#{j}] = r#{j};" }.join(" ")
      (lines + ["}"]).join("\n")
    end

    # a strided gather of n floats at offsets rel (span floats from p) as whole-vector loads and a shuffle tree
    def self.gather_helper(n, rel, name, t, span)
      nv = -(-span / 32)
      vo = (0...nv).map { |j| [32 * j, span - 32].min }
      out = ["static inline #{t} #{name}(const float* p) {"] + vo.each_with_index.map { |o, j| " __tg_gv v#{j} = *(const __tg_gvu*)(p+#{o});" }
      chunks = (0...-(-n / 32)).map do |c|
        parts = []
        nv.times do |j|
          lanes = (32 * c...[n, 32 * c + 32].min).select { |i| [rel[i] / 32, nv - 1].min == j }.to_h { |i| [i - 32 * c, rel[i] - vo[j]] }
          next if lanes.empty?
          parts << ["__builtin_shufflevector(v#{j}, v#{j}, #{(0...32).map { |i| lanes.fetch(i, -1) }.join(",")})", lanes.keys.to_set]
        end
        while parts.size > 1
          nxt = parts.each_slice(2).select { |s| s.size == 2 }.map do |(a, la), (b, lb)|
            ["__builtin_shufflevector(#{a}, #{b}, #{(0...32).map { |i| la.include?(i) ? i : lb.include?(i) ? 32 + i : -1 }.join(",")})", la | lb]
          end
          parts = nxt + (parts.size.odd? ? [parts[-1]] : [])
        end
        parts[0][0]
      end
      w = 32
      while chunks.size > 1
        chunks << chunks[-1] if chunks.size.odd?
        chunks = chunks.each_slice(2).map { |a, b| "__builtin_shufflevector(#{a}, #{b}, #{(0...2 * w).to_a.join(",")})" }
        w *= 2
      end
      tail = (n % 32).zero? ? "r; }" : "__builtin_shufflevector(r, r, #{(0...n).to_a.join(",")}); }"
      out << " __auto_type r = #{chunks[0]}; return (#{t})#{tail}"
      out.join("\n")
    end

    # u8/s8 x u8/s8 vrmpy tensor-core op (the V65 TC): A's 4 bytes as a scalar (u8 x u8) or splat (the signed forms)
    def self.vrmpy_helper(name, dstr_a, dstr_b, dstr_c, a_unsigned:, b_unsigned:)
      call = if a_unsigned && b_unsigned
               "__builtin_HEXAGON_V6_vrmpyub_acc_128B(c, b, a_scalar)"
             else
               vv = a_unsigned ? "__builtin_HEXAGON_V6_vrmpybusv_acc_128B" : "__builtin_HEXAGON_V6_vrmpybv_acc_128B"
               "#{vv}(c, __builtin_HEXAGON_V6_lvsplatw_128B(a_scalar), b)"
             end
      "static inline #{dstr_c} __#{name}(#{dstr_a} a, #{dstr_b} b, #{dstr_c} c) {\n" \
        "  unsigned int a_scalar; __builtin_memcpy(&a_scalar, &a, 4);\n  return #{call};\n}"
    end

    # the hand-kernel helpers a kernel's custom calls pull in, by the call's name
    CUSTOM_HELPERS = { "__hmx_qadd_chunk(" => :hmx_qadd, "__dw_hvx(" => :dw_hvx, "__dw_prep" => :dw_hvx, "__msda_call(" => :msda,
                       "__rowcopy(" => :rowcopy, "__softmax_h16(" => :softmax_h16, "__softmax_grp(" => :softmax_grp,
                       "__hmx_q4_gemm(" => :q4, "__hmx_attn" => :hmx_attn, "__attn_sm_vtcm(" => :attn_sm }.freeze

    # render_kernel's helper prelude, after the tensor-core helpers, in its order. f (all optional):
    #   qf_mul: widths   qf_math: {exp2:, recip:, sqrt:, log2: widths}   hf_exp2: widths   cmp_mask, cmp_float: widths
    #   h2f, qacc, sf_barrier, hmx_acc, l2box: true   hmx_vtcm_kb: the HMX VTCM grant (256)
    #   transposes: [[type, n]]   gathers: [[n, rel, name, type, span]]
    #   custom: [the kernel's custom call strings]   gathered, hmx_tile: [param slots]   resident: [[slot, priority]]
    #   msda_kernel_h, q4_h: the hand headers' text (hexagon_attention / hmx_q4 ports) when those calls are used
    def self.prelude(f, vtype: ->(n) { "float#{n}" }, htype: ->(n) { "__fp16#{n}" })
      out = qf_helpers(f.fetch(:qf_mul, []), vtype:)
      qm = qf_math_helpers(f.fetch(:qf_math, {}), vtype:)
      if out.none? { |p| p.start_with?("typedef float __hvx_f ") }
        out += qm
      else
        out += qm.reject { |h| h.start_with?("typedef float __hvx_f", "static inline __hvx_f __hvx_mulsf", "static inline __hvx_f __hvx_bar") }
      end
      out += hf_exp2_helpers(f.fetch(:hf_exp2, []), vtype: htype)
      out += cmp_helpers(f.fetch(:cmp_mask, []), f.fetch(:cmp_float, []))
      out << H2F if f[:h2f]
      out << QACC if f[:qacc]
      out << SF_BARRIER if f[:sf_barrier]
      out += f.fetch(:transposes, []).sort.map { |t, n| transpose_helper(t, n) }
      unless f.fetch(:gathers, []).empty?
        out += ["typedef float __tg_gv __attribute__((ext_vector_type(32)));",
                "typedef float __tg_gvu __attribute__((ext_vector_type(32), aligned(4)));"]
        out += f[:gathers].map { |g| gather_helper(*g) }
      end
      out << hmx_acc_helpers(vtcm_kb: f.fetch(:hmx_vtcm_kb, 256)) if f[:hmx_acc]
      out << L2BOX if f[:l2box]
      calls = f.fetch(:custom, [])
      uses = ->(key) { calls.any? { |c| CUSTOM_HELPERS.any? { |pre, k| k == key && (key == :msda ? c.include?(pre) : c.start_with?(pre)) } } }
      out << HMX_QADD_HELPERS if uses.(:hmx_qadd)
      out << DW_HVX_HELPERS if uses.(:dw_hvx)
      out << (f.fetch(:msda_kernel_h) + MSDA_CALL) if uses.(:msda)
      out << ROWCOPY if uses.(:rowcopy)
      out << SOFTMAX_H16 if uses.(:softmax_h16)
      out << SOFTMAX_GRP if uses.(:softmax_grp)
      out << f.fetch(:q4_h) if uses.(:q4)
      if uses.(:hmx_attn) then out << ATTN_SOFTMAX_H + HMX_ATTN_H
      elsif uses.(:attn_sm) then out << ATTN_SOFTMAX_H
      end
      out << "/* vtcm-gathered: #{f[:gathered].sort.join(",")} */" unless f.fetch(:gathered, []).empty?
      out << "/* hmx-tile: #{f[:hmx_tile].sort.join(",")} */" unless f.fetch(:hmx_tile, []).empty?
      out << "/* vtcm-resident: #{f[:resident].sort.map { |j, p| "#{j}=#{p}" }.join(",")} */" unless f.fetch(:resident, []).empty?
      out
    end

    # the HMX fp16 tile op (hexagon_hmx WMMA, D = C + A.B in 32 x 32 fp16 tiles): a double reference under HMX_REF, else one
    # HMX load pair through VTCM
    def self.hmx_wmma_helper(name, vt) = HMX_WMMA_TEMPLATE.gsub("@NAME@", name).gsub("@VT@", vt)

    HMX_AO = 65_536 # activation staging, ahead of the operand pool in VTCM

    # the HMX accumulator helpers for a VTCM grant of vtcm_kb (the fork's HMX_VTCM_KB): A and B tile cache slots share what is past
    # the staging, 32 KB and the 256 KB window (128 B slots); at 320 KB or less the fixed 76 + 40
    def self.hmx_acc_helpers(vtcm_kb: 256, rq_stub: 0)
      ca, cb = vtcm_kb > 320 ? [(vtcm_kb - HMX_AO / 1024 - 32 - 256) / 2, 128] : [76, 40]
      HMX_ACC_TEMPLATE.gsub("@CA@", ca.to_s).gsub("@CB@", cb.to_s).gsub("@AO@", HMX_AO.to_s)
                      .gsub("@RQSTUB@", "#define HMX_RQ_STUB #{rq_stub}")
    end

    # the int8 :cm tile op (hexagon_hmx_i8): D = C + A.B exact in int32 from four byte-plane stores
    def self.hmx_i8_wmma_helper(name, vt_a, vt_b, vt_c)
      HMX_I8_WMMA_TEMPLATE.gsub("@NAME@", name).gsub("@VA@", vt_a).gsub("@VB@", vt_b).gsub("@VC@", vt_c)
    end

    # qf32 vector log2
    QF_LOG2_V = <<~'C'.chomp
      static inline __hvx_f __tg_log2_v(__hvx_f x) { __hvx_i b = __builtin_bit_cast(__hvx_i, x), d = (b > 0) & (b < 0x00800000); __hvx_i bs = (d & __builtin_bit_cast(__hvx_i, x * 1.8446744073709552e19f)) | (~d & b), e = (bs - 0x3f400000) >> 23; __hvx_i d1 = bs - (e << 23) - 0x3f800000; __hvx_f ef = __builtin_convertvector(e + (d & -64), __hvx_f); __hvx_f m1 = __builtin_convertvector(d1, __hvx_f) * __builtin_bit_cast(__hvx_f, 0x34000000 - ((d1 >> 31) & 0x800000)); __hvx_f s = __hvx_mulsf(m1, __tg_recip_v(m1 + 2.0f)), s2 = __hvx_mulsf(s, s); __hvx_f t = __hvx_mulsf(0.4374550283f * s2 + 0.5764790177f, s2) + 0.9618012905120f; __hvx_f r = __hvx_mulsf(t, __hvx_mulsf(s, s2)) + ef + s * 2.8853900432586669922f + s * 3.2734474483568488616e-08f; __hvx_i ri = __builtin_bit_cast(__hvx_i, r), z = (b & 0x7fffffff) == 0, neg = (b < 0) & ~z, big = b >= 0x7f800000; ri = (z & (__hvx_i)0xff800000) | (neg & (__hvx_i)0x7fc00000) | (big & b) | (~(z | neg | big) & ri); return __builtin_bit_cast(__hvx_f, ri); }
    C

    # scalar log2
    QF_LOG2_S = <<~'C'.chomp
      static inline float __tg_log2_s(float x) { int b; __builtin_memcpy(&b, &x, 4); if ((b & 0x7fffffff) == 0) return -__builtin_inff(); if (b < 0) return __builtin_nanf(""); if (b >= 0x7f800000) return x; int d = b < 0x00800000; if (d) { x *= 1.8446744073709552e19f; __builtin_memcpy(&b, &x, 4); } int e = (b - 0x3f400000) >> 23, mb = b - (e << 23); float m; __builtin_memcpy(&m, &mb, 4); float s = (m - 1.0f) * __tg_recip_s(m + 1.0f), s2 = s * s, t = (0.4374550283f * s2 + 0.5764790177f) * s2 + 0.9618012905120f; return t * (s * s2) + (float)(e - 64 * d) + s * 2.8853900432586669922f + s * 3.2734474483568488616e-08f; }
    C

    # hf exp2 (HVX_HF_EXP2=2)
    HF_EXP2 = <<~'C'.chomp
      typedef __fp16 __hvx_h __attribute__((ext_vector_type(64)));
      typedef short __hvx_hs __attribute__((ext_vector_type(64)));
      static inline __hvx_h __hvx_hfb(__hvx_h a) { __asm__("" : "+v"(a)); return a; }
      static inline __hvx_h __tg_exp2_h(__hvx_h x) {
        const __hvx_h magic = (__hvx_h)(__fp16)1536.0f;
        __hvx_h xc = __builtin_elementwise_min(__builtin_elementwise_max(x, (__hvx_h)(__fp16)-14.0f), (__hvx_h)(__fp16)15.99f);
        __hvx_h r = __hvx_hfb(xc + magic);
        __hvx_hs n = __builtin_bit_cast(__hvx_hs, r) - (__hvx_hs)(short)0x6600;
        __hvx_h g = __hvx_hfb(__hvx_hfb(r - magic) - xc);
        __hvx_h p = __hvx_hfb(__hvx_hfb(g * (__fp16)0.00961813f) + (__fp16)-0.0555041f);
        p = __hvx_hfb(__hvx_hfb(p * g) + (__fp16)0.2402265f);
        p = __hvx_hfb(__hvx_hfb(p * g) + (__fp16)-0.6931472f);
        p = __hvx_hfb(__hvx_hfb(p * g) + (__fp16)1.0f);
        __hvx_hs b = __builtin_bit_cast(__hvx_hs, p) + (n << 10);
        b = x < (__hvx_h)(__fp16)-14.0f ? (__hvx_hs)(short)0 : b;
        b = x >= (__hvx_h)(__fp16)16.0f ? (__hvx_hs)(short)0x7C00 : b;
        return __builtin_bit_cast(__hvx_h, b);
      }
    C

    # hf exp2 in qf16 (HVX_HF_EXP2=1, the default)
    HF_EXP2_QF16 = <<~'C'.chomp
      #include <hexagon_types.h>
      #include <hvx_hexagon_protos.h>
      typedef __fp16 __hvx_h __attribute__((ext_vector_type(64)));
      static inline HVX_Vector __tg_hsplat(float f) { union { __fp16 h; short s; } u; u.h = (__fp16)f; return Q6_Vh_vsplat_R(u.s); }
      static inline __hvx_h __tg_exp2_h(__hvx_h xh) {
        const HVX_Vector x = __builtin_bit_cast(HVX_Vector, xh), lo = __tg_hsplat(-14.f), hi = __tg_hsplat(15.99f), sixteen = __tg_hsplat(16.f),
                         magic = Q6_Vh_vsplat_R(0x6600), inf = Q6_Vh_vsplat_R(0x7C00), zero = Q6_V_vzero();
        HVX_Vector xc = Q6_Vhf_vmin_VhfVhf(Q6_Vhf_vmax_VhfVhf(x, lo), hi);
        HVX_Vector r = Q6_Vhf_equals_Vqf16(Q6_Vqf16_vadd_VhfVhf(xc, magic));
        HVX_Vector n = Q6_Vh_vsub_VhVh(r, magic);
        HVX_Vector g = Q6_Vqf16_vsub_Vqf16Vhf(Q6_Vqf16_vsub_VhfVhf(r, magic), xc);
        HVX_Vector p = Q6_Vqf16_vadd_Vqf16Vhf(Q6_Vqf16_vmpy_Vqf16Vhf(g, __tg_hsplat(0.00961813f)), __tg_hsplat(-0.0555041f));
        p = Q6_Vqf16_vadd_Vqf16Vhf(Q6_Vqf16_vmpy_Vqf16Vqf16(p, g), __tg_hsplat(0.2402265f));
        p = Q6_Vqf16_vadd_Vqf16Vhf(Q6_Vqf16_vmpy_Vqf16Vqf16(p, g), __tg_hsplat(-0.6931472f));
        p = Q6_Vqf16_vadd_Vqf16Vhf(Q6_Vqf16_vmpy_Vqf16Vqf16(p, g), __tg_hsplat(1.f));
        HVX_Vector e = Q6_Vh_vadd_VhVh(Q6_Vhf_equals_Vqf16(p), Q6_Vh_vasl_VhR(n, 10));
        e = Q6_V_vmux_QVV(Q6_Q_vcmp_gt_VhfVhf(lo, x), zero, e);
        e = Q6_V_vmux_QVV(Q6_Q_vcmp_gt_VhfVhf(sixteen, x), e, inf);
        return __builtin_bit_cast(__hvx_h, e);
      }
    C

    # an inline, bit-exact scalar half -> float
    H2F = <<~'C'.chomp
      static inline float __tg_h2f(unsigned short u) { unsigned e = (u >> 10) & 31u, m = u & 1023u, s = (u & 0x8000u) << 16; unsigned b = e == 31u ? (s | 0x7f800000u | (m << 13)) : (s | ((e + 112u) << 23) | (m << 13)); float f; __builtin_memcpy(&f, &b, 4); float d = (float)m * 5.9604644775390625e-8f; return e ? f : (s ? -d : d); }
    C

    # a qf32 accumulator kept unconverted across a reduce loop
    QACC = <<~'C'.chomp
      typedef float __hvx_f __attribute__((ext_vector_type(32)));
      typedef int __hvx_v __attribute__((vector_size(128)));
      #define __QB(x) __builtin_bit_cast(__hvx_v, (x))
      #define __QMUL(a, b) __builtin_HEXAGON_V6_vmpy_qf32_sf_128B(__QB(a), __QB(b))
      #define __QADD(a, b) __builtin_HEXAGON_V6_vadd_qf32_128B((a), (b))
      #define __QIN(a) __builtin_HEXAGON_V6_vadd_sf_128B(__QB(a), __builtin_HEXAGON_V6_vd0_128B())
      #define __QSF(a) __builtin_HEXAGON_V6_vconv_sf_qf32_128B(__QB(a))
    C

    # float -> int bitcast barrier
    SF_BARRIER = <<~'C'.chomp
      typedef float __hvx_f __attribute__((ext_vector_type(32)));
      static inline __hvx_f __hvx_sfbar(__hvx_f a) { __asm__("" : "+v"(a)); return a; }
    C

    # one l2fetch box (and the nobox / nofetch of VTCM parameters)
    L2BOX = <<~'C'.chomp
      /* one l2fetch box: `height` rows of `width` bytes at `stride` (the 64-bit form, 16-bit fields): _l2_plan in ops_dsp.py */
      static inline void __tg_l2box(const char* p, unsigned stride, unsigned width, unsigned height) {
        if (stride >= 65536u || width >= 65536u || height >= 65536u || !height || !width) return;
        __builtin_HEXAGON_Y5_l2fetch((void*)p, ((long long)stride << 32) | ((long long)width << 16) | height);
      }
    C

    # HMX_ACC: the accumulator kept in the HMX across the reduce loop, tile packing and caches, as a template (@CA@ / @CB@ tile
    # cache slots, @AO@ the activation staging offset, @RQSTUB@): hmx_acc_helpers fills it in
    HMX_ACC_TEMPLATE = <<~'C'
      #pragma clang diagnostic ignored "-Wunused-function"
      #pragma clang diagnostic ignored "-Wunused-variable"
      typedef __fp16 __hmx_h32 __attribute__((ext_vector_type(32)));
      typedef __fp16 __hmx_h64 __attribute__((aligned(128),ext_vector_type(64)));
      typedef __fp16 __hmx_h128 __attribute__((aligned(128),ext_vector_type(128)));
      typedef int __hmx_v __attribute__((vector_size(128)));
      typedef int __hmx_vp __attribute__((vector_size(256)));
      #ifdef HMX_REF
      /* rows r0, r1 (32 fp16 each, 64-byte aligned) -> dst[2j + i] = row_i[j] (one HMX row pair) */
      static inline void __hmx_pack2(__fp16* dst, const __fp16* r0, const __fp16* r1) {
        for (int j = 0; j < 32; j++) { dst[2 * j] = r0[j]; dst[2 * j + 1] = r1[j]; }
      }
      /* rows r0, r1 of two horizontally adjacent tiles (64 fp16 each, 128-byte aligned) -> both tiles' row pair */
      static inline void __hmx_pack2x2(__fp16* d0, __fp16* d1, const __fp16* r0, const __fp16* r1) {
        for (int j = 0; j < 32; j++) { d0[2*j] = r0[j]; d0[2*j+1] = r1[j]; d1[2*j] = r0[32+j]; d1[2*j+1] = r1[32+j]; }
      }
      static inline void __hmx_pack2x2_blk(__fp16* d0, __fp16* d1, const __fp16* r0, const __fp16* r1) {
        for (int q = 0; q < 16; q++) __hmx_pack2x2(d0 + 64 * q, d1 + 64 * q, r0 + 2 * q * (r1 - r0), r0 + (2 * q + 1) * (r1 - r0));
      }
      #else
      /* one halfword vshuff of two full 128-byte rows gives the row pair of both tiles (low half: tile n, high half: n+1) */
      static inline void __hmx_pack2x2(__fp16* d0, __fp16* d1, const __fp16* r0, const __fp16* r1) {
        __hmx_vp p = __builtin_HEXAGON_V6_vshuffvdd_128B(*(const __hmx_v*)r1, *(const __hmx_v*)r0, -2);
        *(__hmx_v*)d0 = __builtin_HEXAGON_V6_lo_128B(p);
        *(__hmx_v*)d1 = __builtin_HEXAGON_V6_hi_128B(p);
      }
      /* one K block (32 rows at a constant row stride from r0) of two adjacent tiles: loads issued in batches of 8 rows before the
       * shuffles and VTCM stores (as 16 separate __hmx_pack2x2 calls the stores may alias the next rows' loads, so every load
       * waits for the previous store) */
      static inline void __hmx_pack2x2_blk(__fp16* d0, __fp16* d1, const __fp16* r0, const __fp16* r1) {
        const char* p = (const char*)r0;
        int st = (int)((const char*)r1 - (const char*)r0);
        for (int q0 = 0; q0 < 16; q0 += 4) {
          __hmx_v x0 = *(const __hmx_v*)(p + (2*q0+0) * st), x1 = *(const __hmx_v*)(p + (2*q0+1) * st);
          __hmx_v x2 = *(const __hmx_v*)(p + (2*q0+2) * st), x3 = *(const __hmx_v*)(p + (2*q0+3) * st);
          __hmx_v x4 = *(const __hmx_v*)(p + (2*q0+4) * st), x5 = *(const __hmx_v*)(p + (2*q0+5) * st);
          __hmx_v x6 = *(const __hmx_v*)(p + (2*q0+6) * st), x7 = *(const __hmx_v*)(p + (2*q0+7) * st);
          __hmx_vp a = __builtin_HEXAGON_V6_vshuffvdd_128B(x1, x0, -2), b = __builtin_HEXAGON_V6_vshuffvdd_128B(x3, x2, -2);
          __hmx_vp c = __builtin_HEXAGON_V6_vshuffvdd_128B(x5, x4, -2), d = __builtin_HEXAGON_V6_vshuffvdd_128B(x7, x6, -2);
          __hmx_v* o0 = (__hmx_v*)(d0 + 64 * q0);
          __hmx_v* o1 = (__hmx_v*)(d1 + 64 * q0);
          o0[0] = __builtin_HEXAGON_V6_lo_128B(a); o1[0] = __builtin_HEXAGON_V6_hi_128B(a);
          o0[1] = __builtin_HEXAGON_V6_lo_128B(b); o1[1] = __builtin_HEXAGON_V6_hi_128B(b);
          o0[2] = __builtin_HEXAGON_V6_lo_128B(c); o1[2] = __builtin_HEXAGON_V6_hi_128B(c);
          o0[3] = __builtin_HEXAGON_V6_lo_128B(d); o1[3] = __builtin_HEXAGON_V6_hi_128B(d);
        }
      }
      /* the same with HVX: an aligned 128-byte load never leaves the row's 128-byte block (rows are 64-byte aligned), vror brings
       * the row to the low half, one halfword vshuff interleaves the pair */
      static inline void __hmx_pack2(__fp16* dst, const __fp16* r0, const __fp16* r1) {
        __hmx_v a = __builtin_HEXAGON_V6_vror_128B(*(const __hmx_v*)((unsigned)r0 & ~127u), (int)(unsigned)r0);
        __hmx_v b = __builtin_HEXAGON_V6_vror_128B(*(const __hmx_v*)((unsigned)r1 & ~127u), (int)(unsigned)r1);
        *(__hmx_v*)dst = __builtin_HEXAGON_V6_lo_128B(__builtin_HEXAGON_V6_vshuffvdd_128B(b, a, -2));
      }
      #endif
      #ifndef HMX_IDX
      #define HMX_IDX(i, j) (64 * ((i) / 2) + 2 * (j) + ((i) % 2))
      #endif
      #ifdef HMX_REF
      #ifndef __HMX_CONV
      #define __HMX_CONV
      /* bit-level fp16 <-> double (the freestanding qemu link has no __extendhfsf2/__truncdfhf2) */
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
      #endif
      @RQSTUB@
      static __fp16 __hmx_ra[2][1024] __attribute__((aligned(128))), __hmx_rb[2][1024] __attribute__((aligned(128)));
      static __fp16 __hmx_ro[1024] __attribute__((aligned(128)));
      static double __hmx_racc[1024];
      static int __hmx_t;
      static inline __fp16* __hmx_sa(void) { return __hmx_ra[__hmx_t]; }
      static inline __fp16* __hmx_sb(void) { return __hmx_rb[__hmx_t]; }
      #define __HMX_CA @CA@
      #define __HMX_CB @CB@
      static __fp16 __hmx_rca[__HMX_CA + __HMX_CB][1024] __attribute__((aligned(128)));  /* one pool, B after A (as in VTCM) */
      static inline __fp16* __hmx_ca(int i) { return __hmx_rca[i]; }
      static inline __fp16* __hmx_cb(int i) { return __hmx_rca[__HMX_CA + i]; }
      static inline void __hmx_begin(void) { for (int i = 0; i < 1024; i++) __hmx_racc[i] = 0.0; }
      static inline void __hmx_mac(__fp16* a, __fp16* b) {
        const unsigned short *A = (const unsigned short*)a, *B = (const unsigned short*)b;
        for (int m = 0; m < 32; m++) for (int n = 0; n < 32; n++) {
          double s = 0.0;
          for (int k = 0; k < 32; k++) s += __hmx_h2d(A[HMX_IDX(m, k)]) * __hmx_h2d(B[HMX_IDX(k, n)]);
          __hmx_racc[HMX_IDX(m, n)] += s;
        }
        __hmx_t ^= 1;
      }
      static inline void __hmx_mac_span(__fp16* a, __fp16* b, int kt) {
        for (int k = 0; k < kt; k++) { __hmx_mac(a + 1024 * k, b + 1024 * k); }
      }
      static inline __fp16* __hmx_store(void) {
        unsigned short* o = (unsigned short*)__hmx_ro;
        for (int i = 0; i < 1024; i++) { o[i] = __hmx_d2h(__hmx_racc[i]); __hmx_racc[i] = 0.0; }
        return __hmx_ro;
      }
      static __fp16 __hmx_ro2[1024] __attribute__((aligned(128)));
      static inline __fp16* __hmx_store2(void) {
        unsigned short* o = (unsigned short*)__hmx_ro2;
        for (int i = 0; i < 1024; i++) { o[i] = __hmx_d2h(__hmx_racc[i]); __hmx_racc[i] = 0.0; }
        return __hmx_ro2;
      }
      #else
      extern unsigned char* __hmx_vtcm;
      extern unsigned int __hmx_gen;
      static int __hmx_t;
      /* VTCM (2 KB aligned): A stage x2 @0, B stage x2 @4 KB, out @8 KB, bias table @10 KB */
      static inline __fp16* __hmx_sa(void) { return (__fp16*)(__hmx_vtcm + 2048 * __hmx_t); }
      static inline __fp16* __hmx_sb(void) { return (__fp16*)(__hmx_vtcm + 4096 + 2048 * __hmx_t); }
      /* tile caches: A slots from @AO@ bytes, B slots after them (HMX_VTCM_KB: the runtime gives that much, 256 KB aligned) */
      #define __HMX_CA @CA@
      #define __HMX_CB @CB@
      static inline __fp16* __hmx_ca(int i) { return (__fp16*)(__hmx_vtcm + @AO@ + 2048 * i); }
      static inline __fp16* __hmx_cb(int i) { return (__fp16*)(__hmx_vtcm + @AO@ + 2048 * (__HMX_CA + i)); }
      static inline void __hmx_begin(void) {
        static unsigned int init = 0;
        if (init != __hmx_gen) {
          for (int j = 0; j < 64; j++) ((unsigned int*)(__hmx_vtcm + 10240))[j] = 0;  /* zero bias */
          __asm__ volatile("bias = mxmem(%0)" :: "r"(__hmx_vtcm + 10240) : "memory");
          __asm__ volatile("mxmem(%0,%1):after.hf = acc" :: "r"(__hmx_vtcm + 8192), "r"(0) : "memory");  /* clear the accumulator */
          init = __hmx_gen;
        }
      }
      static inline void __hmx_mac(__fp16* a, __fp16* b) {
        __asm__ volatile("{ activation.hf = mxmem(%0,%1):deep\n weight.hf = mxmem(%2,%3) }" :: "r"(a), "r"(2047), "r"(b), "r"(2047) : "memory");
        __hmx_t ^= 1;
      }
      static inline void __hmx_mac_span(__fp16* a, __fp16* b, int kt) {  /* kt consecutive K tiles, <= 32 per load pair */
        for (int k0 = 0; k0 < kt; k0 += 32) {
          int n = kt - k0 < 32 ? kt - k0 : 32;
          __asm__ volatile("{ activation.hf = mxmem(%0,%1):deep\n weight.hf = mxmem(%2,%3) }" :: "r"(a + 1024 * k0), "r"(n * 2048 - 1),
                           "r"(b + 1024 * k0), "r"(n * 2048 - 1) : "memory");
        }
      }
      static inline __fp16* __hmx_store(void) {
        __asm__ volatile("mxmem(%0,%1):after.hf = acc" :: "r"(__hmx_vtcm + 8192), "r"(0) : "memory");
        return (__fp16*)(__hmx_vtcm + 8192);
      }
      /* the second output tile of a horizontal pair (VTCM @12 KB, free between the bias table and the tile caches) */
      static inline __fp16* __hmx_store2(void) {
        __asm__ volatile("mxmem(%0,%1):after.hf = acc" :: "r"(__hmx_vtcm + 12288), "r"(0) : "memory");
        return (__fp16*)(__hmx_vtcm + 12288);
      }
      #endif
      /* output tile row pair q (IDX layout: rows 2q, 2q+1 interleaved) -> two 32-element rows at 64-byte aligned pointers */
      #ifdef HMX_REF
      static inline void __hmx_out2(__fp16* d0, __fp16* d1, const __fp16* o) {
        for (int j = 0; j < 32; j++) { d0[j] = o[2 * j]; d1[j] = o[2 * j + 1]; }
      }
      static inline void __hmx_deal2(__fp16* d, const __fp16* o) {
        for (int q = 0; q < 2; q++) __hmx_out2(d + 64 * q, d + 64 * q + 32, o + 64 * q);
      }
      /* row pair q of two horizontally adjacent output tiles (o0: columns 0..31, o1: 32..63) -> two full 64-element rows */
      static inline void __hmx_outp(__fp16* d0, __fp16* d1, const __fp16* o0, const __fp16* o1) {
        for (int j = 0; j < 32; j++) { d0[j] = o0[2*j]; d1[j] = o0[2*j+1]; d0[32+j] = o1[2*j]; d1[32+j] = o1[2*j+1]; }
      }
      #else
      static inline void __hmx_store64(__fp16* d, __hmx_v v) {  /* v's low 64 bytes -> d (64-byte aligned): byte-predicated vmem store
                                                                   (no read of the destination block; the clang predicate builtins
                                                                   assert in this toolchain, so the predicate is set in asm) */
        unsigned base = (unsigned)d & ~127u;
        if ((unsigned)d & 64u) {
          v = __builtin_HEXAGON_V6_vror_128B(v, 64);
          __asm__ volatile("q0 = vsetq(%2)\n if (!q0) vmem(%0+#0) = %1" :: "r"(base), "v"(v), "r"(64) : "q0", "memory");
        } else {
          __asm__ volatile("q0 = vsetq(%2)\n if (q0) vmem(%0+#0) = %1" :: "r"(base), "v"(v), "r"(64) : "q0", "memory");
        }
      }
      static inline void __hmx_out2(__fp16* d0, __fp16* d1, const __fp16* o) {
        __hmx_v v = __builtin_HEXAGON_V6_vdealh_128B(*(const __hmx_v*)o);  /* even halfwords (row 2q) low, odd (row 2q+1) high */
        __hmx_store64(d0, v);
        __hmx_store64(d1, __builtin_HEXAGON_V6_vror_128B(v, 64));
      }
      /* row pair q of two horizontally adjacent output tiles -> two full, 128-byte aligned 64-element rows: one vdealh per tile,
       * vmux/vror to combine the halves (the hand kernel's hmx_unpack2), plain aligned stores (no predicate, no half lines) */
      static inline void __hmx_outp(__fp16* d0, __fp16* d1, const __fp16* o0, const __fp16* o1) {
        /* one halfword deal of the two tiles' row-pair vectors: evens (row 2q of both tiles) low, odds (row 2q+1) high */
        __hmx_vp w = __builtin_HEXAGON_V6_vdealvdd_128B(*(const __hmx_v*)o1, *(const __hmx_v*)o0, -2);
        *(__hmx_v*)d0 = __builtin_HEXAGON_V6_lo_128B(w);
        *(__hmx_v*)d1 = __builtin_HEXAGON_V6_hi_128B(w);
      }
      /* output row pairs q, q+1 -> rows 2q..2q+3 in order into a 256-byte accumulator-array vector: one vdealh per register (as
       * a __builtin_shufflevector clang doesn't find that and builds it lane by lane through the stack). The stores are asm: as C
       * stores clang forwards the registers into the epilogue's 32-lane row loads and assembles every row lane by lane (vinsert) */
      static inline void __hmx_deal2(__fp16* d, const __fp16* o) {
        __asm__ volatile("vmem(%0+#0) = %1" :: "r"(d), "v"(__builtin_HEXAGON_V6_vdealh_128B(((const __hmx_v*)o)[0])) : "memory");
        __asm__ volatile("vmem(%0+#0) = %1" :: "r"(d + 64), "v"(__builtin_HEXAGON_V6_vdealh_128B(((const __hmx_v*)o)[1])) : "memory");
      }
      #endif
      /* deferred output (HMX_DEFER): a tile (pair) is stored to one of two VTCM slot pairs and converted to its rows (HVX) only after the
       * next tile's load pair is issued, so the conversion runs while the HMX computes instead of waiting on each store; the last
       * pending tile is converted by __hmx_flush() at the end of the call */
      static int __hmx_ob, __hmx_pn;
      static const __fp16 *__hmx_pp, *__hmx_pq;
      static __fp16* __hmx_pr[32];
      #ifdef HMX_REF
      static __fp16 __hmx_rd[4][1024] __attribute__((aligned(128)));
      static inline const __fp16* __hmx_store_d(int k) {
        const __fp16* o = __hmx_store();
        for (int i = 0; i < 1024; i++) __hmx_rd[2 * __hmx_ob + k][i] = o[i];
        return __hmx_rd[2 * __hmx_ob + k];
      }
      #else
      static inline const __fp16* __hmx_store_d(int k) {  /* VTCM @8 KB / 12 KB (the plain stores' slots) or @16 KB / 20 KB */
        unsigned char* o = __hmx_vtcm + (__hmx_ob ? 16384 : 8192) + 4096 * k;
        __asm__ volatile("mxmem(%0,%1):after.hf = acc" :: "r"(o), "r"(0) : "memory");
        return (const __fp16*)o;
      }
      #endif
      static inline void __hmx_flush(void) {
      #ifndef HMX_REF
        if (__hmx_pn == 2) {
          /* four row pairs at a time, their tile vectors loaded before any row is stored (one at a time, each store kept the next
             loads waiting: the conversion was ~0.2 us per tile pair, longer than the products it overlaps) */
          const __hmx_v *p = (const __hmx_v*)__hmx_pp, *q = (const __hmx_v*)__hmx_pq;
          for (int g = 0; g < 16; g += 4) {
            __hmx_v a0 = p[g], a1 = p[g + 1], a2 = p[g + 2], a3 = p[g + 3], b0 = q[g], b1 = q[g + 1], b2 = q[g + 2], b3 = q[g + 3];
            __fp16 *d[8];
            for (int i = 0; i < 8; i++) d[i] = __hmx_pr[2 * g + i];
            __hmx_vp w0 = __builtin_HEXAGON_V6_vdealvdd_128B(b0, a0, -2), w1 = __builtin_HEXAGON_V6_vdealvdd_128B(b1, a1, -2);
            __hmx_vp w2 = __builtin_HEXAGON_V6_vdealvdd_128B(b2, a2, -2), w3 = __builtin_HEXAGON_V6_vdealvdd_128B(b3, a3, -2);
            *(__hmx_v*)d[0] = __builtin_HEXAGON_V6_lo_128B(w0); *(__hmx_v*)d[1] = __builtin_HEXAGON_V6_hi_128B(w0);
            *(__hmx_v*)d[2] = __builtin_HEXAGON_V6_lo_128B(w1); *(__hmx_v*)d[3] = __builtin_HEXAGON_V6_hi_128B(w1);
            *(__hmx_v*)d[4] = __builtin_HEXAGON_V6_lo_128B(w2); *(__hmx_v*)d[5] = __builtin_HEXAGON_V6_hi_128B(w2);
            *(__hmx_v*)d[6] = __builtin_HEXAGON_V6_lo_128B(w3); *(__hmx_v*)d[7] = __builtin_HEXAGON_V6_hi_128B(w3);
          }
          __hmx_pn = 0;
          return;
        }
      #endif
        if (__hmx_pn == 2) for (int q = 0; q < 16; q++) __hmx_outp(__hmx_pr[2 * q], __hmx_pr[2 * q + 1], __hmx_pp + 64 * q, __hmx_pq + 64 * q);
        else if (__hmx_pn == 1) for (int q = 0; q < 16; q++) __hmx_out2(__hmx_pr[2 * q], __hmx_pr[2 * q + 1], __hmx_pp + 64 * q);
        __hmx_pn = 0;
      }
      static inline void __hmx_pend(int n, const __fp16* p, const __fp16* q) { __hmx_pn = n; __hmx_pp = p; __hmx_pq = q; __hmx_ob ^= 1; }
      /* raw-tile buffers (a fp16 PARAM with layout "hmx_tile", nn/onnx.py's attention S^T and P): tinygrad indexes them
       * as a row-major (rows, LD) matrix, the HMX kernels write and read them as raw tiles -- tile (row tile a, column tile b) at
       * (b * rows / 32 + a) * 1024, in the HMX's own layout (row pairs interleaved), so neither side converts. __hmx_rawb: the raw B
       * operand's base, set at the start of the call */
      static __fp16* __hmx_rawb;
      static inline void __hmx_tcopy(__fp16* d, const __fp16* s, int nt) {
        for (int i = 0; i < 16 * nt; i++) ((__hmx_v*)d)[i] = ((const __hmx_v*)s)[i];
      }
      #ifdef HMX_REF
      static inline void __hmx_store_raw(__fp16* d) { const __fp16* o = __hmx_store(); for (int i = 0; i < 1024; i++) d[i] = o[i]; }
      static inline void __hmx_store_rawv(__fp16* d, int vt) { (void)vt; __hmx_store_raw(d); }
      static inline int __hmx_vt(const void* p, unsigned n) { (void)p; (void)n; return 0; }
      static inline void __hmx_mac_span_raw(__fp16* a, __fp16* b, int kt) { __hmx_mac_span(a, b, kt); }
      #else
      extern unsigned int __hmx_vtcm_size __attribute__((weak));
      static inline int __hmx_vt(const void* p, unsigned n) {  /* p .. p + n in the VTCM this run holds, 2 KB aligned */
        unsigned o = (unsigned)p - (unsigned)__hmx_vtcm;
        return &__hmx_vtcm_size != 0 && ((unsigned)p & 2047u) == 0 && o < __hmx_vtcm_size && n <= __hmx_vtcm_size - o;
      }
      /* a raw tile out of the accumulator: straight into a VTCM destination, else through the output slot */
      static inline void __hmx_store_raw(__fp16* d) {
        if (__hmx_vt(d, 2048)) __asm__ volatile("mxmem(%0,%1):after.hf = acc" :: "r"(d), "r"(0) : "memory");
        else __hmx_tcopy(d, __hmx_store(), 1);
      }
      /* the same with the VTCM test done once per call (vt, a local the kernel sets: a static was reloaded after every asm store) */
      static inline void __hmx_store_rawv(__fp16* d, int vt) {
        if (vt) __asm__ volatile("mxmem(%0,%1):after.hf = acc" :: "r"(d), "r"(0) : "memory");
        else __hmx_tcopy(d, __hmx_store(), 1);
      }
      /* kt K tiles: a from the tile cache, b raw tiles in a row -- read in place when in VTCM (load pairs split where either side
       * crosses a 256 KB window), else copied 32 at a time into the B slots */
      static inline void __hmx_span_w(__fp16* a, __fp16* b, int kt) {
        for (int k0 = 0; k0 < kt;) {
          unsigned pa = (unsigned)(a + 1024 * k0), pb = (unsigned)(b + 1024 * k0);
          int n = kt - k0 < 32 ? kt - k0 : 32, na = (int)((((pa >> 18) + 1) << 18) - pa) / 2048, nb = (int)((((pb >> 18) + 1) << 18) - pb) / 2048;
          if (na < n) n = na;
          if (nb < n) n = nb;
          __asm__ volatile("{ activation.hf = mxmem(%0,%1):deep\n weight.hf = mxmem(%2,%3) }"
                           :: "r"(pa), "r"(n * 2048 - 1), "r"(pb), "r"(n * 2048 - 1) : "memory");
          k0 += n;
        }
      }
      static inline void __hmx_mac_span_raw(__fp16* a, __fp16* b, int kt) {
        if (__hmx_vt(b, 2048u * kt)) { __hmx_span_w(a, b, kt); return; }
        for (int k0 = 0; k0 < kt; k0 += 32) {
          int n = kt - k0 < 32 ? kt - k0 : 32;
          __hmx_tcopy(__hmx_cb(0), b + 1024 * k0, n);
          __hmx_span_w(a + 1024 * k0, __hmx_cb(0), n);
        }
      }
      #endif
      /* packed tiles of read-only operands are memoized by their first row pointer (same pointer = same tile within one
       * kernel call); __hmx_call_start() invalidates at every call */
      static const void* __hmx_tag_a[__HMX_CA];
      static const void* __hmx_tag_b[__HMX_CB];
      static unsigned char __hmx_rr_a[__HMX_CA], __hmx_rr_b[__HMX_CB];
      /* L2-prefetch the next K block of a 32-row operand (32 rows x 64 bytes at the row stride of r0, r1) */
      static inline void __hmx_prefetch_next(const __fp16* r0, const __fp16* r1) {
      #ifndef HMX_REF
        unsigned stride = (unsigned)((const char*)r1 - (const char*)r0);
        if (stride < 65536u) __builtin_HEXAGON_Y4_l2fetch((void*)((const char*)r0 + 32 * stride), (stride << 16) | (64u << 8) | 32u);
      #else
        (void)r0; (void)r1;
      #endif
      }
      /* one l2fetch box: `height` rows of `width` bytes at `stride` (the 64-bit form: 16-bit fields, any panel in one box). One at a
       * time: an l2fetch issued while another is in flight replaces it -- row-by-row boxes fetched little more than the last row
       * (BEVFormer's 2528-row value projection, A from DDR: 0.5 -> 0.18 ms per call on the V69) */
      static inline void __hmx_l2box(const void* p, unsigned stride, unsigned width, unsigned height) {
      #ifndef HMX_REF
        if (stride >= 65536u || width >= 65536u || height >= 65536u || !height) return;
        __builtin_HEXAGON_Y5_l2fetch((void*)p, ((long long)stride << 32) | ((long long)width << 16) | height);
      #else
        (void)p; (void)stride; (void)width; (void)height;
      #endif
      }
      /* L2-prefetch a whole K panel of a 32-column operand: rows x 64 bytes at the row stride of r0, r1 (l2fetch height <= 255) */
      static inline void __hmx_prefetch_panel(const __fp16* r0, const __fp16* r1, int rows) {
        __hmx_l2box(r0, (unsigned)((const char*)r1 - (const char*)r0), 64u, (unsigned)rows);
      }
      /* the same for a pair of adjacent 32-column tiles packed together: whole 128-byte row lines. `ahead`: also fetch the next
       * pair's panel (the next 128 bytes of every row), which then streams in while this pair packs (only when the row stride
       * leaves room for it, i.e. the operand is wider than this pair) */
      static inline void __hmx_prefetch_panel2(const __fp16* r0, const __fp16* r1, int rows, int ahead) {
        unsigned stride = (unsigned)((const char*)r1 - (const char*)r0);
        int next = ahead && stride >= 256u;
        if (ahead == 2) { if (next) __hmx_l2box((const char*)r0 + 128, stride, 128u, (unsigned)rows); }  /* this pair's came as "next" */
        else __hmx_l2box(r0, stride, next ? 256u : 128u, (unsigned)rows);
      }
      /* L2-prefetch the K panel of a 32-row operand (A: 32 rows of K columns): each row's `bytes` contiguous bytes at the row stride
       * of r0, r1. __hmx_prefetch_panel is the 32-column (B) shape; used on A it fetched 32*kt rows -- far past the operand, which
       * faults the PD on the phone once that lands on an unmapped page. */
      static inline void __hmx_prefetch_rows(const __fp16* r0, const __fp16* r1, int bytes) {
        __hmx_l2box(r0, (unsigned)((const char*)r1 - (const char*)r0), (unsigned)bytes, 32u);
      }
      static inline void __hmx_call_start(void) {
        __hmx_pn = 0;
        for (int i = 0; i < __HMX_CA; i++) { __hmx_tag_a[i] = 0; __hmx_rr_a[i] = 0; }
        for (int i = 0; i < __HMX_CB; i++) { __hmx_tag_b[i] = 0; __hmx_rr_b[i] = 0; }
      }
      /* returns the cached tile for key k, or 0 after claiming its slot (*slot = where to pack) */
      /* set-associative on the K index: set k owns slots [k*ways, k*ways+ways); ways and k are known when the kernel is rendered
       * (ways = slots / K tiles), round-robin replacement */
      static inline __fp16* __hmx_lookup(const void** tags, unsigned char* rr, __fp16* (*at)(int), const void* key, int k, int ways,
                                         __fp16** slot) {
        const void** t = tags + k * ways;
        for (int w = 0; w < ways; w++) if (t[w] == key) return at(k * ways + w);
        int v = rr[k]; rr[k] = (unsigned char)(v + 1 == ways ? 0 : v + 1);
        t[v] = key; *slot = at(k * ways + v); return 0;
      }
      /* ---- int8 ":cm" accumulator in HMX (hexagon_hmx_i8): A crouton = 64 rows x 32 bytes row-major, B block = W(k, n) at byte
       * 128*(k/4) + 4*n + k%4; the exact int32 tile comes out of four non-saturating byte-plane stores ---- */
      typedef int __hmx_iv __attribute__((vector_size(128)));
      #ifdef HMX_REF
      static unsigned char __hmx_i8a[2][2048] __attribute__((aligned(128)));
      static signed char __hmx_i8b[2][1024] __attribute__((aligned(128)));
      static int __hmx_i8acc[2048] __attribute__((aligned(128))), __hmx_i8out[2048] __attribute__((aligned(128)));
      static int __hmx_i8t;
      static inline unsigned char* __hmx_i8sa(void) { return __hmx_i8a[__hmx_i8t]; }
      static inline signed char* __hmx_i8sb(void) { return __hmx_i8b[__hmx_i8t]; }
      static inline void __hmx_i8_begin(void) { for (int i = 0; i < 2048; i++) __hmx_i8acc[i] = 0; }
      static inline void __hmx_i8_pack_a4(unsigned char* d, const unsigned char* r0, const unsigned char* r1, const unsigned char* r2, const unsigned char* r3) {
        for (int j = 0; j < 32; j++) { d[j] = r0[j]; d[32 + j] = r1[j]; d[64 + j] = r2[j]; d[96 + j] = r3[j]; }
      }
      static inline void __hmx_i8_copy_a(unsigned char* d, const unsigned char* src) { for (int i = 0; i < 2048; i++) d[i] = src[i]; }
      static inline void __hmx_i8_pack_b4(signed char* d, const signed char* r0, const signed char* r1, const signed char* r2, const signed char* r3) {
        for (int n = 0; n < 32; n++) { d[4 * n] = r0[n]; d[4 * n + 1] = r1[n]; d[4 * n + 2] = r2[n]; d[4 * n + 3] = r3[n]; }
      }
      static inline void __hmx_i8_mac(const void* av, const void* bv) {
        const unsigned char* a = (const unsigned char*)av; const signed char* b = (const signed char*)bv;
        for (int m = 0; m < 64; m++) for (int n = 0; n < 32; n++) {
          int s = 0;
          for (int k = 0; k < 32; k++) s += (int)a[32 * m + k] * (int)b[128 * (k / 4) + 4 * n + k % 4];
          __hmx_i8acc[32 * m + n] += s;
        }
      }
      static inline const unsigned char* __hmx_i8_store(void) {
        for (int i = 0; i < 2048; i++) { __hmx_i8out[i] = __hmx_i8acc[i]; __hmx_i8acc[i] = 0; }
        return (const unsigned char*)__hmx_i8out;
      }
      static inline void __hmx_i8_addq(int* acc, const unsigned char* P, int q) {
        for (int i = 0; i < 128; i++) acc[i] += ((const int*)P)[128 * q + i];
      }
      static inline void __hmx_i8_pack_b4x4(signed char* d0, signed char* d1, signed char* d2, signed char* d3, const signed char* r0,
                                            const signed char* r1, const signed char* r2, const signed char* r3) {
        __hmx_i8_pack_b4(d0, r0, r1, r2, r3); __hmx_i8_pack_b4(d1, r0 + 32, r1 + 32, r2 + 32, r3 + 32);
        __hmx_i8_pack_b4(d2, r0 + 64, r1 + 64, r2 + 64, r3 + 64); __hmx_i8_pack_b4(d3, r0 + 96, r1 + 96, r2 + 96, r3 + 96);
      }
      static inline void __hmx_i8_pack_a4x4(unsigned char* d0, unsigned char* d1, unsigned char* d2, unsigned char* d3, const unsigned char* r0,
                                            const unsigned char* r1, const unsigned char* r2, const unsigned char* r3) {
        __hmx_i8_pack_a4(d0, r0, r1, r2, r3); __hmx_i8_pack_a4(d1, r0 + 32, r1 + 32, r2 + 32, r3 + 32);
        __hmx_i8_pack_a4(d2, r0 + 64, r1 + 64, r2 + 64, r3 + 64); __hmx_i8_pack_a4(d3, r0 + 96, r1 + 96, r2 + 96, r3 + 96);
      }
      static int __hmx_i8acc2[2048], __hmx_i8out2[2048];
      static inline void __hmx_i8_mac2(const void* av, const void* bv) {
        const unsigned char* a = (const unsigned char*)av; const signed char* b = (const signed char*)bv;
        for (int m = 0; m < 64; m++) for (int n = 0; n < 32; n++) {
          int s0 = 0, s1 = 0;
          for (int k = 0; k < 32; k++) { s0 += (int)a[32 * m + k] * (int)b[128 * (k / 4) + 4 * n + k % 4]; s1 += (int)a[32 * m + k] * (int)b[1024 + 128 * (k / 4) + 4 * n + k % 4]; }
          __hmx_i8acc[32 * m + n] += s0; __hmx_i8acc2[32 * m + n] += s1;
        }
      }
      static inline const unsigned char* __hmx_i8_store2(unsigned char* P) {
        for (int i = 0; i < 2048; i++) { ((int*)P)[i] = __hmx_i8acc2[i]; __hmx_i8acc2[i] = 0; }
        return __hmx_i8_store();
      }
      #else
      /* VTCM: A stage @0 (2 KB), B stage @2 KB (1 KB), plane tables @4 KB (4 x 256 B), byte planes @8 KB (8 KB); tile caches in
       * the fp16 path's slots (__hmx_ca / __hmx_cb, 2 KB each) from @AO */
      static inline unsigned char* __hmx_i8sa(void) { return __hmx_vtcm; }
      static inline signed char* __hmx_i8sb(void) { return (signed char*)(__hmx_vtcm + 2048); }
      static inline void __hmx_i8_begin(void) {
        static unsigned int init = 0;
        if (init != __hmx_gen) {
          static const unsigned short sc[4] = {0x6000, 0x4000, 0x2000, 0x0800};  /* x1, /2^8, /2^16, /2^24 */
          for (int p = 0; p < 4; p++)
            for (int j = 0; j < 32; j++) { ((unsigned int*)(__hmx_vtcm + 4096))[64 * p + j] = sc[p]; ((unsigned int*)(__hmx_vtcm + 4096))[64 * p + 32 + j] = 0; }
          init = __hmx_gen;
        }
        __asm__ volatile("mxclracc" ::: "memory");
      }
      typedef int __hmx_vu __attribute__((vector_size(128), aligned(1)));
      static inline __hmx_v __hmx_row32(const void* r) {
        /* the 32 bytes at r in lanes 0..31. A row inside its 128-byte line: the aligned line rotated. Otherwise (rows at 8-byte
         * steps, e.g. a stride-2 stem's overlapping windows) an unaligned load -- which reads up to 96 bytes past the row: the
         * runtime keeps 128 bytes of slack after every buffer */
        unsigned o = (unsigned)r & 127u;
        if (__builtin_expect(o <= 96u, 1)) return __builtin_HEXAGON_V6_vror_128B(*(const __hmx_v*)((unsigned)r & ~127u), (int)o);
        return (__hmx_v)*(const __hmx_vu*)r;
      }
      static inline void __hmx_i8_pack_a4(unsigned char* d, const unsigned char* r0, const unsigned char* r1, const unsigned char* r2, const unsigned char* r3) {
        __hmx_vp x = __builtin_HEXAGON_V6_vshuffvdd_128B(__hmx_row32(r1), __hmx_row32(r0), -32);
        __hmx_vp y = __builtin_HEXAGON_V6_vshuffvdd_128B(__hmx_row32(r3), __hmx_row32(r2), -32);
        *(__hmx_v*)d = __builtin_HEXAGON_V6_lo_128B(__builtin_HEXAGON_V6_vshuffvdd_128B(__builtin_HEXAGON_V6_lo_128B(y), __builtin_HEXAGON_V6_lo_128B(x), -64));
      }
      static inline void __hmx_i8_pack_b4(signed char* d, const signed char* r0, const signed char* r1, const signed char* r2, const signed char* r3) {
        __hmx_vp x = __builtin_HEXAGON_V6_vshuffvdd_128B(__hmx_row32(r1), __hmx_row32(r0), -1);
        __hmx_vp y = __builtin_HEXAGON_V6_vshuffvdd_128B(__hmx_row32(r3), __hmx_row32(r2), -1);
        *(__hmx_v*)d = __builtin_HEXAGON_V6_lo_128B(__builtin_HEXAGON_V6_vshuffvdd_128B(__builtin_HEXAGON_V6_lo_128B(y), __builtin_HEXAGON_V6_lo_128B(x), -2));
      }
      /* 64 activation rows that are one contiguous 2 KB (rows at a 32-byte stride: a 32-channel-block layout) -> the tile: 16
       * unaligned 128-byte loads, 16 aligned stores */
      typedef int __hmx_i8vu __attribute__((vector_size(128), aligned(1)));
      static inline void __hmx_i8_copy_a(unsigned char* d, const unsigned char* src) {
        for (int q = 0; q < 16; q++) ((__hmx_v*)d)[q] = (__hmx_v)((const __hmx_i8vu*)src)[q];
      }
      static inline void __hmx_i8_mac(const void* a, const void* b) {
        __asm__ volatile("{ activation.ub = mxmem(%0,%1):cm\n weight.b = mxmem(%2,%3) }" :: "r"(a), "r"(0x7ff), "r"(b), "r"(0x3ff) : "memory");
      }
      static inline const unsigned char* __hmx_i8_store(void) {  /* the exact int32 tile as four byte planes (VTCM @8 KB) */
        unsigned char* P = __hmx_vtcm + 8192;
        for (int p = 0; p < 4; p++) {
          __asm__ volatile("bias = mxmem2(%0)" :: "r"(__hmx_vtcm + 4096 + 256 * p) : "memory");
          if (p < 3) __asm__ volatile("mxmem(%0,%1):after:retain:cm.ub = acc" :: "r"(P + 2048 * p), "r"(0) : "memory");
          else __asm__ volatile("mxmem(%0,%1):after:cm.ub = acc" :: "r"(P + 2048 * p), "r"(0) : "memory");
        }
        return P;
      }
      /* four rows (k..k+3, 128-byte aligned lines) of four horizontally adjacent 32-column tiles -> each tile's 128-byte W-layout
       * row group: byte interleave of the row pairs, then halfword interleave (d0..d3: tiles n..n+3) */
      static inline void __hmx_i8_pack_b4x4(signed char* d0, signed char* d1, signed char* d2, signed char* d3, const signed char* r0,
                                            const signed char* r1, const signed char* r2, const signed char* r3) {
        __hmx_vp x = __builtin_HEXAGON_V6_vshuffvdd_128B(*(const __hmx_v*)r1, *(const __hmx_v*)r0, -1);
        __hmx_vp y = __builtin_HEXAGON_V6_vshuffvdd_128B(*(const __hmx_v*)r3, *(const __hmx_v*)r2, -1);
        __hmx_vp lo = __builtin_HEXAGON_V6_vshuffvdd_128B(__builtin_HEXAGON_V6_lo_128B(y), __builtin_HEXAGON_V6_lo_128B(x), -2);
        __hmx_vp hi = __builtin_HEXAGON_V6_vshuffvdd_128B(__builtin_HEXAGON_V6_hi_128B(y), __builtin_HEXAGON_V6_hi_128B(x), -2);
        *(__hmx_v*)d0 = __builtin_HEXAGON_V6_lo_128B(lo); *(__hmx_v*)d1 = __builtin_HEXAGON_V6_hi_128B(lo);
        *(__hmx_v*)d2 = __builtin_HEXAGON_V6_lo_128B(hi); *(__hmx_v*)d3 = __builtin_HEXAGON_V6_hi_128B(hi);
      }
      /* four rows (128-byte aligned lines, e.g. 4 NHWC pixels of 128 channels) -> the 128-byte row group of each of four activation
       * tiles (channel blocks 0..3): a 4x4 transpose of 32-byte blocks, two vshuff stages; each line is read once for four tiles */
      static inline void __hmx_i8_pack_a4x4(unsigned char* d0, unsigned char* d1, unsigned char* d2, unsigned char* d3, const unsigned char* r0,
                                            const unsigned char* r1, const unsigned char* r2, const unsigned char* r3) {
        __hmx_vp x = __builtin_HEXAGON_V6_vshuffvdd_128B(*(const __hmx_v*)r1, *(const __hmx_v*)r0, -32);
        __hmx_vp y = __builtin_HEXAGON_V6_vshuffvdd_128B(*(const __hmx_v*)r3, *(const __hmx_v*)r2, -32);
        __hmx_vp lo = __builtin_HEXAGON_V6_vshuffvdd_128B(__builtin_HEXAGON_V6_lo_128B(y), __builtin_HEXAGON_V6_lo_128B(x), -64);
        __hmx_vp hi = __builtin_HEXAGON_V6_vshuffvdd_128B(__builtin_HEXAGON_V6_hi_128B(y), __builtin_HEXAGON_V6_hi_128B(x), -64);
        *(__hmx_v*)d0 = __builtin_HEXAGON_V6_lo_128B(lo); *(__hmx_v*)d1 = __builtin_HEXAGON_V6_hi_128B(lo);
        *(__hmx_v*)d2 = __builtin_HEXAGON_V6_lo_128B(hi); *(__hmx_v*)d3 = __builtin_HEXAGON_V6_hi_128B(hi);
      }
      /* weight :deep: 64 columns (b = [tile n | tile n+1], 2 KB) into both accumulators */
      static inline void __hmx_i8_mac2(const void* a, const void* b) {
        __asm__ volatile("{ activation.ub = mxmem(%0,%1):cm\n weight.b = mxmem(%2,%3):deep }" :: "r"(a), "r"(0x7ff), "r"(b), "r"(0x7ff) : "memory");
      }
      /* both accumulators of a :deep pair as byte planes: the first (tile n) @8 KB, the second (n+1) at P */
      static inline const unsigned char* __hmx_i8_store2(unsigned char* P) {  /* P: 8 KB of VTCM for the second tile's planes */
        const unsigned char* P0 = __hmx_i8_store();
        for (int p = 0; p < 4; p++) {
          __asm__ volatile("bias = mxmem2(%0)" :: "r"(__hmx_vtcm + 4096 + 256 * p) : "memory");
          if (p < 3) __asm__ volatile("mxmem(%0,%1):after:retain:cm.ub = acc" :: "r"(P + 2048 * p), "r"(0) : "memory");
          else __asm__ volatile("mxmem(%0,%1):after:cm.ub = acc" :: "r"(P + 2048 * p), "r"(0) : "memory");
        }
        return P0;
      }
      /* acc (int32, 128-byte aligned) += tile rows 4q .. 4q+3 (128 ints) from the byte planes: one byte -> word interleave */
      static inline void __hmx_i8_addq(int* acc, const unsigned char* P, int q) {
        const __hmx_v* v = (const __hmx_v*)P;
        __hmx_vp b01 = __builtin_HEXAGON_V6_vshuffvdd_128B(v[16 + q], v[q], -1), b23 = __builtin_HEXAGON_V6_vshuffvdd_128B(v[48 + q], v[32 + q], -1);
        __hmx_vp w0 = __builtin_HEXAGON_V6_vshuffvdd_128B(__builtin_HEXAGON_V6_lo_128B(b23), __builtin_HEXAGON_V6_lo_128B(b01), -2);
        __hmx_vp w1 = __builtin_HEXAGON_V6_vshuffvdd_128B(__builtin_HEXAGON_V6_hi_128B(b23), __builtin_HEXAGON_V6_hi_128B(b01), -2);
        __hmx_iv* a = (__hmx_iv*)acc;
        a[0] += (__hmx_iv)__builtin_HEXAGON_V6_lo_128B(w0); a[1] += (__hmx_iv)__builtin_HEXAGON_V6_hi_128B(w0);
        a[2] += (__hmx_iv)__builtin_HEXAGON_V6_lo_128B(w1); a[3] += (__hmx_iv)__builtin_HEXAGON_V6_hi_128B(w1);
      }
      #endif
      /* ---- ORT-exact requantization of 32 int32 accumulators (QLinearConv / a QDQ Conv or MatMul after ORT's QDQ fusion):
       *   y = clamp(rne(fp32(fp32(a + b) * m)) + zy, lo, 255)
       * in integer HVX ops. V69 HVX has no IEEE fp32 (its sf encodings compute qf32 on the phone; hexagon-sim runs them as IEEE, so
       * the simulator can't catch that), so ORT's two fp32 roundings are emulated exactly: fp32(acc) = |acc| rounded to 24
       * significant bits (RNE), the 24 x 24-bit mantissa product with m's mantissa exact in two words, rounded to 24 bits (RNE),
       * then to an integer (RNE) at the combined exponent, saturated. m > 0, normal ---- */
      typedef int __hmx_i32x32 __attribute__((ext_vector_type(32)));
      typedef float __hmx_f32x32 __attribute__((ext_vector_type(32)));
      #ifdef HMX_REF
      static inline unsigned char __hmx_rq1s(int a, int b, float m, int zy, int lo) {
        volatile float f = (float)(a + b), v = f * m;
        float l = (float)(lo - zy), h = (float)(255 - zy), c = v < l ? l : v > h ? h : v;
        volatile float t = c + 12582912.0f;
        return (unsigned char)((int)(t - 12582912.0f) + zy);
      }
      static inline void __hmx_rq1(unsigned char* d, __hmx_i32x32 a, __hmx_i32x32 b, __hmx_f32x32 m, int zy, int lo) {
        for (int i = 0; i < 32; i++) d[i] = __hmx_rq1s(a[i], b[i], m[i], zy, lo);
      }
      static inline void __hmx_rq4(unsigned char* d0, unsigned char* d1, unsigned char* d2, unsigned char* d3, const int* acc,
                                   __hmx_i32x32 b, __hmx_f32x32 m, int zy, int lo) {
        const __hmx_i32x32* a = (const __hmx_i32x32*)acc;
        __hmx_rq1(d0, a[0], b, m, zy, lo); __hmx_rq1(d1, a[1], b, m, zy, lo); __hmx_rq1(d2, a[2], b, m, zy, lo); __hmx_rq1(d3, a[3], b, m, zy, lo);
      }
      typedef unsigned int __hmx_u32x32 __attribute__((ext_vector_type(32)));
      #define __hmx_rq4f(d0, d1, d2, d3, acc, b, m, zy, lo, fl) __hmx_rq4(d0, d1, d2, d3, acc, b, m, zy, lo)
      #define __hmx_rq4x(d0, d1, d2, d3, acc, b, m, zy, lo) do {} while (0)
      static inline int __hmx_rq_any(__hmx_u32x32 fl) { (void)fl; return 0; }
      #else
      typedef unsigned int __hmx_u32x32 __attribute__((ext_vector_type(32)));
      static inline __hmx_u32x32 __hmx_bitlen(__hmx_u32x32 x) { return (__hmx_u32x32)32 - (__hmx_u32x32)__builtin_HEXAGON_V6_vcl0w_128B((__hmx_v)x); }
      static inline __hmx_u32x32 __hmx_rne_shr(__hmx_u32x32 q, __hmx_u32x32 sh) {  /* rne(q / 2^sh), sh in [0, 31] */
        __hmx_u32x32 one = 1, r = q >> sh, rem = q & ((one << sh) - one), half = (one << sh) >> one;
        __hmx_i32x32 up = (sh > 0) & ((rem > half) | ((rem == half) & ((r & one) == one)));
        return r + ((__hmx_u32x32)up & one);
      }
      /* 32 int32 accumulators (+ bias) and m's fp32 bits -> 32 words y in [lo, 255]; out of line: only for rows with some
       * |acc| > 2^24 */
      __attribute__((noinline)) static __hmx_v __hmx_rqw(__hmx_i32x32 acc, __hmx_u32x32 mbits, int zy, int lo) {
        __hmx_u32x32 one = 1, z = 0;
        __hmx_i32x32 neg = acc < 0;
        __hmx_u32x32 u = (__hmx_u32x32)(neg ? -acc : acc), na = __hmx_bitlen(u), sa = na > 24 ? na - 24 : z;
        __hmx_u32x32 ma = __hmx_rne_shr(u, sa), mm = (mbits & 0x7fffff) | 0x800000;           /* fp32(acc) = ma 2^sa, m = mm 2^em */
        __hmx_i32x32 em = (__hmx_i32x32)((mbits >> 23) & 255) - 150;
        __hmx_u32x32 al = ma & 0xfff, ah = ma >> 12, ml = mm & 0xfff, mh = mm >> 12;          /* ma * mm = hw 2^24 + lw, exact */
        __hmx_u32x32 t1 = ah * ml + al * mh, lf = al * ml + ((t1 & 0xfff) << 12);
        __hmx_u32x32 lw = lf & 0xffffff, hw = ah * mh + (t1 >> 12) + (lf >> 24);
        __hmx_u32x32 n = hw > z ? __hmx_bitlen(hw) + 24 : __hmx_bitlen(lw), sp = n > 24 ? n - 24 : z;   /* product -> 24 bits */
        __hmx_u32x32 q = (hw << (24 - sp)) | (lw >> sp), rem = lw & ((one << sp) - one), half = (one << sp) >> one;
        __hmx_i32x32 up = (sp > z) & ((rem > half) | ((rem == half) & ((q & one) == one)));
        __hmx_u32x32 pq = q + ((__hmx_u32x32)up & one);
        __hmx_i32x32 e = (__hmx_i32x32)sa + em + (__hmx_i32x32)sp;                               /* value = pq 2^e */
        __hmx_u32x32 left = (__hmx_u32x32)(e > 8 ? 9 : e), s = (__hmx_u32x32)(-e);
        __hmx_u32x32 yl = pq == z ? z : e > 8 ? (__hmx_u32x32)256 : pq > ((__hmx_u32x32)256 >> left) ? (__hmx_u32x32)256 : pq << left;
        __hmx_u32x32 yr = s >= 32 ? z : __hmx_rne_shr(pq, s & 31);
        __hmx_i32x32 y = (__hmx_i32x32)(e >= 0 ? yl : yr);
        y = neg ? -y : y;
        y = y < lo - zy ? lo - zy : y > 255 - zy ? 255 - zy : y;
        return (__hmx_v)(y + zy);
      }
      /* the common case, |acc| <= 2^24 (fp32(acc) exact), as fixed point: r = floor(|acc| 2^L * mm7 / 2^32) = floor(|v| 2^F) with
       * |acc| 2^L normalized below 2^31 and mm7 = m's 24-bit mantissa << 7, F = L + emf (emf = -em - 25); y = round half up of
       * r / 2^F. It differs from ORT only where |v| is within truncation (a unit of r) or ORT's double rounding (|v| 2^-24 <= 2^-16)
       * of a .5: those lanes set *flag and the caller redoes the rows with __hmx_rqw */
      __attribute__((always_inline)) static inline __hmx_v __hmx_rqwf(__hmx_i32x32 acc, __hmx_u32x32 mm7, __hmx_i32x32 emf, int zy, int lo,
                                                                       __hmx_u32x32* flag) {
        __hmx_u32x32 one = 1, u = (__hmx_u32x32)__builtin_HEXAGON_V6_vabsw_128B((__hmx_v)acc);
        __hmx_u32x32 L = __builtin_elementwise_min((__hmx_u32x32)__builtin_HEXAGON_V6_vcl0w_128B((__hmx_v)u) - one, (__hmx_u32x32)30);
        __hmx_u32x32 a = u << L;
        __hmx_vp p = __builtin_HEXAGON_V6_vmpyowh_64_acc_128B(__builtin_HEXAGON_V6_vmpyewuh_64_128B((__hmx_v)a, (__hmx_v)mm7), (__hmx_v)a, (__hmx_v)mm7);
        __hmx_u32x32 r = (__hmx_u32x32)__builtin_HEXAGON_V6_hi_128B(p);
        __hmx_i32x32 F = (__hmx_i32x32)L + emf;
        __hmx_u32x32 Fc = (__hmx_u32x32)__builtin_elementwise_min(__builtin_elementwise_max(F, (__hmx_i32x32)1), (__hmx_i32x32)31);
        __hmx_u32x32 half = one << (Fc - one), y = (r + half) >> Fc;
        __hmx_u32x32 d = (__hmx_u32x32)__builtin_HEXAGON_V6_vabsw_128B((__hmx_v)((__hmx_i32x32)(r & ((one << Fc) - one)) - (__hmx_i32x32)half));
        __hmx_u32x32 win = (one << (__hmx_u32x32)__builtin_elementwise_max(F - 16, (__hmx_i32x32)0)) + 3;
        *flag |= (__hmx_u32x32)(d <= win) & (__hmx_u32x32)(F > 0);
        y = F <= 0 ? (__hmx_u32x32)256 : y;
        __hmx_i32x32 ys = acc < 0 ? -(__hmx_i32x32)y : (__hmx_i32x32)y;
        ys = __builtin_elementwise_min(__builtin_elementwise_max(ys, (__hmx_i32x32)(lo - zy)), (__hmx_i32x32)(255 - zy));
        return (__hmx_v)(ys + zy);
      }
      /* nonzero when some lane of x has |x| > 2^24 (x = OR of a ^ (a >> 31) over the rows) or a flag set (flags: 0 or -1) */
      static inline int __hmx_any_big(__hmx_i32x32 x, __hmx_u32x32 flags) {
        __hmx_v v = __builtin_HEXAGON_V6_vor_128B(__builtin_HEXAGON_V6_vand_128B((__hmx_v)x, __builtin_HEXAGON_V6_lvsplatw_128B((int)0xff000000)), (__hmx_v)flags);
        for (int r = 64; r >= 4; r >>= 1) v = __builtin_HEXAGON_V6_vor_128B(v, __builtin_HEXAGON_V6_vror_128B(v, r));
        return __builtin_HEXAGON_V6_extractw_128B(v, 0);
      }
      /* bytes 32j .. 32j+31 of v to d (32-byte aligned): rotated into place in d's 128-byte line, one byte-predicated store */
      static inline void __hmx_st32(unsigned char* d, __hmx_v v, int j) {
        unsigned off = (unsigned)d & 127u;
        v = __builtin_HEXAGON_V6_vror_128B(v, (int)((32u * (unsigned)j - off) & 127u));
        __asm__ volatile("q0 = vsetq2(%2)\n q1 = vsetq(%3)\n q0 = and(q0, !q1)\n if (q0) vmem(%0+#0) = %1"
                         :: "r"((unsigned)d & ~127u), "v"(v), "r"(off + 32u), "r"(off) : "q0", "q1", "memory");
      }
      __attribute__((always_inline)) static inline void __hmx_rq1(unsigned char* d, __hmx_i32x32 a, __hmx_i32x32 b, __hmx_f32x32 m, int zy, int lo) {
        __hmx_i32x32 x = a + b;
        __hmx_v z = __builtin_HEXAGON_V6_vd0_128B();
        __hmx_u32x32 mb = (__hmx_u32x32)m, mm7 = ((mb & 0x7fffff) | 0x800000) << 7, fl = 0;
        __hmx_i32x32 emf = 125 - (__hmx_i32x32)((mb >> 23) & 255);  /* -em - 25, em = exp - 150 */
      #if HMX_RQ_STUB
        (void)mb; (void)mm7; (void)emf;
        __hmx_v y = (__hmx_v)x;  /* the measurement build: the arithmetic out, the packs and the store in */
      #else
        __hmx_v y = __hmx_rqwf(x, mm7, emf, zy, lo, &fl);
        if (__builtin_expect(__hmx_any_big(x ^ (x >> 31), fl), 0)) y = __hmx_rqw(x, mb, zy, lo);
      #endif
        (void)zy; (void)lo; (void)fl;
        __hmx_st32(d, __builtin_HEXAGON_V6_vpackhub_sat_128B(z, __builtin_HEXAGON_V6_vpackwh_sat_128B(z, y)), 0);
      }
      /* four rows sharing bias and scale (the four rows at acc, one 128-lane accumulator-array vector): the fixed-point fast path,
       * flags (window lanes, |acc| > 2^24) ORed into *fl -- checked once per output tile (__hmx_rq_any: moving a vector to a scalar
       * stalls ~250 cycles, per group it cost 3x the whole requantization) -- then two word -> halfword packs, one halfword -> byte
       * pack, the rows at bytes 0, 32, 64, 96 */
      static inline __hmx_i32x32 __hmx_fp24(__hmx_i32x32 x) {
        /* x rounded to fp32 precision (RNE to 24 significant bits): exact for the fast path, so the accumulators above 2^24 need no
           exact redo (the redo was 15% of the backbone's HMX time) */
        __hmx_i32x32 neg = x >> 31;
        __hmx_u32x32 u = (__hmx_u32x32)((x ^ neg) - neg);
        __hmx_u32x32 na = __hmx_bitlen(u), sa = (__hmx_u32x32)__builtin_elementwise_max((__hmx_i32x32)na - 24, (__hmx_i32x32)0);
        __hmx_u32x32 r = __hmx_rne_shr(u, sa) << sa, ng = (__hmx_u32x32)neg;
        return (__hmx_i32x32)((r ^ ng) - ng);
      }
      __attribute__((always_inline)) static inline void __hmx_rq4f(unsigned char* d0, unsigned char* d1, unsigned char* d2, unsigned char* d3,
          const int* acc, __hmx_i32x32 b, __hmx_f32x32 m, int zy, int lo, __hmx_u32x32* fl) {
        const __hmx_i32x32* a = (const __hmx_i32x32*)acc;
        __hmx_i32x32 x0 = a[0] + b, x1 = a[1] + b, x2 = a[2] + b, x3 = a[3] + b;
      #if HMX_RQ_STUB
        /* HMX_RQ_STUB is a measurement build, not a mode. It keeps the whole epilogue - the bias add, the |acc| > 2^24 flag,
           the two packs, the four stores, the __hmx_rq_any check and the out-of-line __hmx_rq4x exact redo - and replaces only
           the ORT-exact arithmetic of the fast path (__hmx_rqwf: the per-lane normalization, the 24x24 product, the tie window).
           The one thing it also drops is __hmx_rqwf's *fast-path* flag (window lanes), so a tile that would have redone exactly
           no longer does; __hmx_rq4x is data-dependent and dropping its *fast-path* trigger is what makes the A/B isolate the
           arithmetic, so both arms on one tree pay that event rate. It never drops a |acc| > 2^24 redo (that flag is kept in
           rq4f below), and on ResNet-18 no tile takes the exact redo at all, so here the two arms differ by exactly the
           fast-path arithmetic and nothing else. See test/external/dsp/hand/REQUANT_RECONCILE.md. */
        __hmx_v y0 = (__hmx_v)x0, y1 = (__hmx_v)x1, y2 = (__hmx_v)x2, y3 = (__hmx_v)x3;
      #else
        __hmx_u32x32 mb = (__hmx_u32x32)m, mm7 = ((mb & 0x7fffff) | 0x800000) << 7;
        __hmx_i32x32 emf = 125 - (__hmx_i32x32)((mb >> 23) & 255);  /* -em - 25, em = exp - 150 */
        x0 = __hmx_fp24(x0); x1 = __hmx_fp24(x1); x2 = __hmx_fp24(x2); x3 = __hmx_fp24(x3);
        __hmx_v y0 = __hmx_rqwf(x0, mm7, emf, zy, lo, fl), y1 = __hmx_rqwf(x1, mm7, emf, zy, lo, fl);
        __hmx_v y2 = __hmx_rqwf(x2, mm7, emf, zy, lo, fl), y3 = __hmx_rqwf(x3, mm7, emf, zy, lo, fl);
      #endif
        (void)m; (void)zy; (void)lo;
        /* no |acc| > 2^24 flag: __hmx_fp24 rounds those in-lane, so only the window flags (near-ties) send a group to the redo */
        __hmx_v p = __builtin_HEXAGON_V6_vpackhub_sat_128B(__builtin_HEXAGON_V6_vpackwh_sat_128B(y3, y2), __builtin_HEXAGON_V6_vpackwh_sat_128B(y1, y0));
        __hmx_st32(d0, p, 0); __hmx_st32(d1, p, 1); __hmx_st32(d2, p, 2); __hmx_st32(d3, p, 3);
      }
      /* the same four rows through the exact emulation (a tile whose fast path flagged something) */
      __attribute__((noinline)) static void __hmx_rq4x(unsigned char* d0, unsigned char* d1, unsigned char* d2, unsigned char* d3,
          const int* acc, __hmx_i32x32 b, __hmx_f32x32 m, int zy, int lo) {
        const __hmx_i32x32* a = (const __hmx_i32x32*)acc;
        __hmx_u32x32 mb = (__hmx_u32x32)m;
        __hmx_v y0 = __hmx_rqw(a[0] + b, mb, zy, lo), y1 = __hmx_rqw(a[1] + b, mb, zy, lo), y2 = __hmx_rqw(a[2] + b, mb, zy, lo), y3 = __hmx_rqw(a[3] + b, mb, zy, lo);
        __hmx_v p = __builtin_HEXAGON_V6_vpackhub_sat_128B(__builtin_HEXAGON_V6_vpackwh_sat_128B(y3, y2), __builtin_HEXAGON_V6_vpackwh_sat_128B(y1, y0));
        __hmx_st32(d0, p, 0); __hmx_st32(d1, p, 1); __hmx_st32(d2, p, 2); __hmx_st32(d3, p, 3);
      }
      static inline int __hmx_rq_any(__hmx_u32x32 fl) {
        __hmx_v v = (__hmx_v)fl;
        for (int r = 64; r >= 4; r >>= 1) v = __builtin_HEXAGON_V6_vor_128B(v, __builtin_HEXAGON_V6_vror_128B(v, r));
        return __builtin_HEXAGON_V6_extractw_128B(v, 0);
      }
      #endif
    C

    # HMX QLinearAdd chunk
    HMX_QADD_HELPERS = <<~'C'
      #pragma clang diagnostic ignored "-Wunused-function"
      #ifndef __HMX_QADD
      #define __HMX_QADD
      #ifdef HMX_REF
      static void __hmx_qadd_chunk(unsigned char* y, const unsigned char* a, const unsigned char* b, int nvec, float ra, float rb, float fixed,
                                   int ah, int al, int bh, int bl, int sa, int sb, int fq, int F, int win) {
        (void)ah; (void)al; (void)bh; (void)bl; (void)sa; (void)sb; (void)fq; (void)F; (void)win;
        for (int i = 0; i < 128 * nvec; i++) {
          volatile float t1 = ra * (float)a[i], t2 = t1 + fixed, t3 = rb * (float)b[i], v = t3 + t2;
          float c = v < 0.0f ? 0.0f : v > 255.0f ? 255.0f : v;
          volatile float r = c + 12582912.0f;
          y[i] = (unsigned char)(int)(r - 12582912.0f);
        }
      }
      #else
      typedef int __hmx_qv __attribute__((vector_size(128)));
      typedef int __hmx_qvp __attribute__((vector_size(256)));
      /* one word half: v = (a*ma >> sa) + (b*mb >> sb) + fq in 2^-F units from the 12-bit mantissa halves, r = round half up, f = 1
       * where |frac - .5| < win (the sign bit of |frac - half| - win: no vector predicates, their builtins assert in this toolchain) */
      __attribute__((always_inline)) static inline __hmx_qv __hmx_qadd_w(__hmx_qv xa, __hmx_qv xl, __hmx_qv xb, __hmx_qv xm, int sa, int sb,
                                                                          __hmx_qv fq, __hmx_qv half, __hmx_qv mask, __hmx_qv win, int F, __hmx_qv* f) {
        __hmx_qv t = __builtin_HEXAGON_V6_vaddw_128B(__builtin_HEXAGON_V6_vaslw_128B(xa, 12 - sa), __builtin_HEXAGON_V6_vlsrw_128B(xl, sa));
        __hmx_qv u = __builtin_HEXAGON_V6_vaddw_128B(__builtin_HEXAGON_V6_vaslw_128B(xb, 12 - sb), __builtin_HEXAGON_V6_vlsrw_128B(xm, sb));
        __hmx_qv v = __builtin_HEXAGON_V6_vaddw_128B(__builtin_HEXAGON_V6_vaddw_128B(t, u), fq);
        __hmx_qv d = __builtin_HEXAGON_V6_vabsw_128B(__builtin_HEXAGON_V6_vsubw_128B(__builtin_HEXAGON_V6_vand_128B(v, mask), half));
        *f = __builtin_HEXAGON_V6_vlsrw_128B(__builtin_HEXAGON_V6_vsubw_128B(d, win), 31);
        return __builtin_HEXAGON_V6_vasrw_128B(__builtin_HEXAGON_V6_vaddw_128B(v, half), F);
      }
      /* 64 halfword lanes (a, b unpacked): both word halves of the products, straight-line so the two chains interleave */
      __attribute__((always_inline)) static inline __hmx_qv __hmx_qadd_half(__hmx_qv va, __hmx_qv vb, int ah, int al, int bh, int bl, int sa, int sb,
                                                                             __hmx_qv fq, __hmx_qv half, __hmx_qv mask, __hmx_qv win, int F, __hmx_qv* fl) {
        __hmx_qvp pah = __builtin_HEXAGON_V6_vmpyh_128B(va, ah), pal = __builtin_HEXAGON_V6_vmpyh_128B(va, al);
        __hmx_qvp pbh = __builtin_HEXAGON_V6_vmpyh_128B(vb, bh), pbl = __builtin_HEXAGON_V6_vmpyh_128B(vb, bl);
        __hmx_qv f0, f1;
        __hmx_qv r0 = __hmx_qadd_w(__builtin_HEXAGON_V6_lo_128B(pah), __builtin_HEXAGON_V6_lo_128B(pal), __builtin_HEXAGON_V6_lo_128B(pbh),
                                   __builtin_HEXAGON_V6_lo_128B(pbl), sa, sb, fq, half, mask, win, F, &f0);
        __hmx_qv r1 = __hmx_qadd_w(__builtin_HEXAGON_V6_hi_128B(pah), __builtin_HEXAGON_V6_hi_128B(pal), __builtin_HEXAGON_V6_hi_128B(pbh),
                                   __builtin_HEXAGON_V6_hi_128B(pbl), sa, sb, fq, half, mask, win, F, &f1);
        *fl = __builtin_HEXAGON_V6_vsatwh_128B(f1, f0);
        return __builtin_HEXAGON_V6_vsatwh_128B(r1, r0);
      }
      static void __hmx_qadd_chunk(unsigned char* y, const unsigned char* a, const unsigned char* b, int nvec, float ra, float rb, float fixed,
                                   int ah, int al, int bh, int bl, int sa, int sb, int fq, int F, int win) {
        __hmx_qv fl[16] __attribute__((aligned(128))), any = __builtin_HEXAGON_V6_vd0_128B();
        /* the inputs stream from DDR: L2-prefetch the next chunk of both while this one computes (16 lines of 128 bytes) */
        __builtin_HEXAGON_Y4_l2fetch((void*)(a + 2048), (128u << 16) | (128u << 8) | 16u);
        __builtin_HEXAGON_Y4_l2fetch((void*)(b + 2048), (128u << 16) | (128u << 8) | 16u);
        int ahh = (ah << 16) | ah, all = (al << 16) | al, bhh = (bh << 16) | bh, bll = (bl << 16) | bl;
        __hmx_qv fqv = __builtin_HEXAGON_V6_lvsplatw_128B(fq), half = __builtin_HEXAGON_V6_lvsplatw_128B(1 << (F - 1));
        __hmx_qv mask = __builtin_HEXAGON_V6_lvsplatw_128B((1 << F) - 1), winv = __builtin_HEXAGON_V6_lvsplatw_128B(win);
        for (int k = 0; k < nvec; k++) {
          __hmx_qvp ua = __builtin_HEXAGON_V6_vunpackub_128B(((const __hmx_qv*)a)[k]), ub = __builtin_HEXAGON_V6_vunpackub_128B(((const __hmx_qv*)b)[k]);
          __hmx_qv f0, f1;
          __hmx_qv y0 = __hmx_qadd_half(__builtin_HEXAGON_V6_lo_128B(ua), __builtin_HEXAGON_V6_lo_128B(ub), ahh, all, bhh, bll, sa, sb, fqv, half, mask, winv, F, &f0);
          __hmx_qv y1 = __hmx_qadd_half(__builtin_HEXAGON_V6_hi_128B(ua), __builtin_HEXAGON_V6_hi_128B(ub), ahh, all, bhh, bll, sa, sb, fqv, half, mask, winv, F, &f1);
          ((__hmx_qv*)y)[k] = __builtin_HEXAGON_V6_vpackhub_sat_128B(y1, y0);
          fl[k] = __builtin_HEXAGON_V6_vpackhub_sat_128B(f1, f0);
          any = __builtin_HEXAGON_V6_vor_128B(any, fl[k]);
        }
        for (int r = 64; r >= 4; r >>= 1) any = __builtin_HEXAGON_V6_vor_128B(any, __builtin_HEXAGON_V6_vror_128B(any, r));
        if (__builtin_expect(!__builtin_HEXAGON_V6_extractw_128B(any, 0), 1)) return;
        const unsigned long long* fw = (const unsigned long long*)fl;  /* 64-bit words, skipping the (almost always) zero ones */
        for (int w = 0; w < 16 * nvec; w++) {
          unsigned long long bits = fw[w];
          while (bits) {
            int j = __builtin_ctzll(bits) / 8, off = 8 * w + j;
            bits &= ~(0xffull << (8 * j));
            float t1 = __builtin_HEXAGON_F2_sfmpy(ra, __builtin_HEXAGON_F2_conv_w2sf(a[off]));
            float t2 = __builtin_HEXAGON_F2_sfadd(t1, fixed);
            float t3 = __builtin_HEXAGON_F2_sfmpy(rb, __builtin_HEXAGON_F2_conv_w2sf(b[off]));
            int v = __builtin_HEXAGON_F2_conv_sf2w(__builtin_HEXAGON_F2_sfadd(t3, t2));
            y[off] = (unsigned char)(v < 0 ? 0 : v > 255 ? 255 : v);
          }
        }
      }
      #endif
      #endif
    C

    # depthwise conv HVX kernel
    DW_HVX_HELPERS = <<~'C'
      #pragma clang diagnostic ignored "-Wunused-function"
      typedef int __dw_v __attribute__((__vector_size__(128)));
      typedef int __dw_vu __attribute__((__vector_size__(128), aligned(1)));
      typedef int __dw_vp __attribute__((__vector_size__(256)));
      static inline void __dw_hvx(int* restrict y, const unsigned char* restrict x0, const unsigned char* restrict x1, const int* restrict w,
                                  int nb, int Wp, int kh, int G, int P, int Q) {
        for (int b = 0; b < nb; b++) {
          __dw_v acc[4];
          for (int s = 0; s < 4; s++) {
            __dw_v tot = __builtin_HEXAGON_V6_vd0_128B();
            for (int p = 0; p < P; p++) {
              const unsigned char* xp = (p ? x1 : x0) + 128 * b + s;
              __dw_v ap = __builtin_HEXAGON_V6_vd0_128B();
              for (int q = 0; q < Q; q++) {
                __dw_v aq = __builtin_HEXAGON_V6_vd0_128B();
                for (int ky = 0; ky < kh; ky++)
                  for (int g = 0; g < G; g++) {
                    __dw_v a = *(const __dw_vu*)(xp + ky * Wp + 4 * g);
                    int wv = w[(q * kh + ky) * G + g];
                    if (Q == 2 && q == 0) aq = __builtin_HEXAGON_V6_vrmpyub_acc_128B(aq, a, wv);
                    else aq = __builtin_HEXAGON_V6_vrmpybusv_acc_128B(aq, a, __builtin_HEXAGON_V6_lvsplatw_128B(wv));
                  }
                ap += q ? (aq << 8) : aq;
              }
              tot += p ? (ap << 8) : ap;
            }
            acc[s] = tot;
          }
          // acc[s] lane n is output 4n+s: interleave the words of the four vectors back into output order
          __dw_vp p01 = __builtin_HEXAGON_V6_vshuffvdd_128B(acc[1], acc[0], -4);
          __dw_vp p23 = __builtin_HEXAGON_V6_vshuffvdd_128B(acc[3], acc[2], -4);
          __dw_vp q0 = __builtin_HEXAGON_V6_vshuffvdd_128B(__builtin_HEXAGON_V6_lo_128B(p23), __builtin_HEXAGON_V6_lo_128B(p01), -8);
          __dw_vp q1 = __builtin_HEXAGON_V6_vshuffvdd_128B(__builtin_HEXAGON_V6_hi_128B(p23), __builtin_HEXAGON_V6_hi_128B(p01), -8);
          __dw_v* o = (__dw_v*)(y + 128 * b);
          o[0] = __builtin_HEXAGON_V6_lo_128B(q0); o[1] = __builtin_HEXAGON_V6_hi_128B(q0);
          o[2] = __builtin_HEXAGON_V6_lo_128B(q1); o[3] = __builtin_HEXAGON_V6_hi_128B(q1);
        }
      }
      // (C, H, W) unsigned values -> flat padded byte planes [C][Lin]: every plane pre-filled with its pad value, the image rows copied to
      // rows pt.. / columns pl.. of the Hp x Wp image; the low byte and (for 16-bit values) the high byte as separate planes
      static inline void __dw_prep8(unsigned char* restrict lo, const unsigned char* restrict src, int H, int W, int Lin, int Wp, int pt, int pl, int pv) {
        __dw_v fill = __builtin_HEXAGON_V6_lvsplatw_128B(pv * 0x01010101);
        for (int i = 0; i < Lin; i += 128) *(__dw_vu*)(lo + i) = fill;
        for (int y = 0; y < H; y++) {
          unsigned char* d = lo + (pt + y) * Wp + pl; const unsigned char* r = src + y * W;
          for (int x = 0; x < W; x++) d[x] = r[x];
        }
      }
      static inline void __dw_prep16(unsigned char* restrict lo, unsigned char* restrict hi, const unsigned short* restrict src, int H, int W, int Lin, int Wp,
                                     int pt, int pl, int pv) {
        __dw_v fl = __builtin_HEXAGON_V6_lvsplatw_128B((pv & 255) * 0x01010101), fh = __builtin_HEXAGON_V6_lvsplatw_128B((pv >> 8) * 0x01010101);
        for (int i = 0; i < Lin; i += 128) { *(__dw_vu*)(lo + i) = fl; *(__dw_vu*)(hi + i) = fh; }
        for (int y = 0; y < H; y++) {
          unsigned char* dl = lo + (pt + y) * Wp + pl; unsigned char* dh = hi + (pt + y) * Wp + pl; const unsigned short* r = src + y * W;
          for (int x = 0; x < W; x++) { unsigned v = r[x]; dl[x] = v; dh[x] = v >> 8; }
        }
      }
    C

    # the MSDA hand kernel's call (after msda_kernel.h)
    MSDA_CALL = <<~'C'

      static void __msda_call(float* out, const float* value, const float* loc, const float* ref, const float* attw, const unsigned char* vis,
                              int t, int nt, int NV, int S, int H, int W, int M, int D, int P, int Q, int NO, int NVR, int R) {
        msda_args_t a;  /* every field set (no memset: the freestanding mock link has none); only level 0 is read with L = 1 */
        a.NV = NV; a.L = 1; a.H[0] = H; a.W[0] = W; a.start[0] = 0; a.S = S; a.M = M; a.D = D; a.P = P; a.Q = Q; a.NO = NO;
        a.mode = MSDA_REF_PIX; a.NVR = NVR; a.RL = 1; a.R = R; a.RD = 2; a.vdtype = MSDA_F32;
        a.value = value; a.value_u8 = 0; a.vscale = 0; a.vzp = 0; a.loc = loc; a.ref = ref; a.attw = attw; a.vis = vis; a.out = out;
        msda_run(&a, (int)((long)Q * t / nt), (int)((long)Q * (t + 1) / nt));
      }
    C

    # padded row copy
    ROWCOPY = <<~'C'

      #include <hexagon_types.h>
      #include <hvx_hexagon_protos.h>
      static void __rowcopy(void* out, const void* in, int t, int nt, int B, int R, int C, int rows, int cols) {
        int total = B * rows, r0 = (int)((long)total * t / nt), r1 = (int)((long)total * (t + 1) / nt), n = C < cols ? C : cols;
        for (int i = r0; i < r1; i++) {
          int b = i / rows, r = i % rows, m = r < R ? n : 0, j = 0;
          const __fp16* s = (const __fp16*)in + ((long)b * R + r) * C;
          __fp16* d = (__fp16*)out + (long)i * cols;
          for (; j + 64 <= m; j += 64) *(HVX_UVector*)(d + j) = *(const HVX_UVector*)(s + j);
          for (; j < m; j++) d[j] = s[j];
          for (; j + 64 <= cols; j += 64) *(HVX_UVector*)(d + j) = Q6_V_vzero();
          for (; j < cols; j++) d[j] = 0;
        }
      }
    C

    # hf softmax over rows
    SOFTMAX_H16 = <<~'C'

      #include <hexagon_types.h>
      #include <hvx_hexagon_protos.h>
      #define __SM_H(q) Q6_Vhf_equals_Vqf16(q)
      static inline HVX_Vector __sm_hsplat(float f) { union { __fp16 h; short s; } u; u.h = (__fp16)f; return Q6_Vh_vsplat_R(u.s); }
      static void __softmax_h16(void* out, const void* in, int t, int nt, int B, int R, int C, int M, int N, int R2, int C2) {
        const HVX_Vector lo = __sm_hsplat(-13.f), dmin = __sm_hsplat(-20.f), l2e = __sm_hsplat(1.44269504f), seven = __sm_hsplat(7.f),
                         magic = Q6_Vh_vsplat_R(0x6600), c4 = __sm_hsplat(0.00961813f), c3 = __sm_hsplat(-0.0555041f),
                         c2 = __sm_hsplat(0.2402265f), c1 = __sm_hsplat(-0.6931472f), c0 = __sm_hsplat(1.f), one = Q6_Vh_vsplat_R(0x3C00),
                         k2m7 = __sm_hsplat(1.f / 128.f), zero = Q6_V_vzero();
        HVX_Vector buf[32];  /* one row, N <= 2048 */
        __attribute__((aligned(128))) float part[32];
        unsigned short* bu = (unsigned short*)buf;
        int total = B * R2, r0 = (int)((long)total * t / nt), r1 = (int)((long)total * (t + 1) / nt), nv = (N + 63) / 64;
        for (int i = r0; i < r1; i++) {
          int b = i / R2, r = i % R2, j = 0;
          unsigned short* d = (unsigned short*)out + (long)i * C2;
          if (r >= M) { for (; j < C2; j++) d[j] = 0; continue; }
          const unsigned short* s = (const unsigned short*)in + ((long)b * R + r) * C;
          for (; j + 64 <= N; j += 64) buf[j / 64] = *(const HVX_UVector*)(s + j);
          for (; j < nv * 64; j++) bu[j] = j < N ? s[j] : 0xF753;  /* -30000: finite, so x - max stays finite in hf */
          HVX_Vector m = buf[0];
          for (int k = 1; k < nv; k++) m = Q6_Vhf_vmax_VhfVhf(m, buf[k]);
          for (int sh = 64; sh >= 2; sh >>= 1) m = Q6_Vhf_vmax_VhfVhf(m, Q6_V_vror_VR(m, sh));
          HVX_Vector a0 = zero, a1 = zero;
          for (int k = 0; k < nv; k++) {
            /* e = 2^((x - max) log2(e) + 7), lanes below 2^-13 zeroed (the pad lanes among them); 2^n by the 1536.0 magic number,
               2^-g (g = n - t) by a degree-4 polynomial, as test/external/dsp/hand/mcc/mb_hvx.h's mbv_hexp2_n */
            HVX_Vector x = __SM_H(Q6_Vqf16_vadd_VhfVhf(__SM_H(Q6_Vqf16_vmpy_VhfVhf(Q6_Vhf_vmax_VhfVhf(__SM_H(Q6_Vqf16_vsub_VhfVhf(buf[k], m)), dmin), l2e)), seven));
            HVX_VectorPred keep = Q6_Q_vcmp_gt_VhfVhf(x, lo);
            x = Q6_Vhf_vmax_VhfVhf(x, lo);
            HVX_Vector rr = __SM_H(Q6_Vqf16_vadd_VhfVhf(x, magic)), n = Q6_Vh_vsub_VhVh(rr, magic);
            HVX_Vector g = __SM_H(Q6_Vqf16_vsub_VhfVhf(__SM_H(Q6_Vqf16_vsub_VhfVhf(rr, magic)), x));
            HVX_Vector p = __SM_H(Q6_Vqf16_vadd_VhfVhf(__SM_H(Q6_Vqf16_vmpy_VhfVhf(g, c4)), c3));
            p = __SM_H(Q6_Vqf16_vadd_VhfVhf(__SM_H(Q6_Vqf16_vmpy_VhfVhf(p, g)), c2));
            p = __SM_H(Q6_Vqf16_vadd_VhfVhf(__SM_H(Q6_Vqf16_vmpy_VhfVhf(p, g)), c1));
            p = __SM_H(Q6_Vqf16_vadd_VhfVhf(__SM_H(Q6_Vqf16_vmpy_VhfVhf(p, g)), c0));
            HVX_Vector e = Q6_V_vmux_QVV(keep, Q6_Vh_vadd_VhVh(p, Q6_Vh_vasl_VhR(n, 10)), zero);
            buf[k] = e;
            HVX_VectorPair w = Q6_Wqf32_vmpy_VhfVhf(e, one);
            a0 = Q6_Vqf32_vadd_Vqf32Vqf32(a0, Q6_V_lo_W(w)), a1 = Q6_Vqf32_vadd_Vqf32Vqf32(a1, Q6_V_hi_W(w));
          }
          *(HVX_Vector*)part = Q6_Vsf_equals_Vqf32(Q6_Vqf32_vadd_Vqf32Vqf32(a0, a1));
          float sum = 0.f;
          for (int k = 0; k < 32; k++) sum += part[k];
          const HVX_Vector inv = __sm_hsplat(128.f / sum);  /* e <= 128 and sum >= 128: P = e * (128 / sum) / 128 stays normal */
          for (int k = 0; k < nv; k++) buf[k] = __SM_H(Q6_Vqf16_vmpy_VhfVhf(__SM_H(Q6_Vqf16_vmpy_VhfVhf(buf[k], inv)), k2m7));
          for (j = 0; j + 64 <= C2 && j < nv * 64; j += 64) *(HVX_UVector*)(d + j) = buf[j / 64];
          for (; j < C2; j++) d[j] = j < nv * 64 ? bu[j] : 0;
        }
      }
    C

    # grouped softmax
    SOFTMAX_GRP = <<~'C'

      #include <hexagon_types.h>
      #include <hvx_hexagon_protos.h>
      typedef float __sg_f __attribute__((ext_vector_type(32)));
      typedef int __sg_i __attribute__((ext_vector_type(32)));
      static inline __sg_f __sg_mul(__sg_f a, __sg_f b) { __asm__("" : "+v"(a)); __asm__("" : "+v"(b)); return a * b; }
      static inline __sg_f __sg_exp2(__sg_f x) {  /* ops_dsp.py's __tg_exp2_v */
        x = __builtin_elementwise_max(x, (__sg_f)(-126.0f));
        __sg_f r = x + 12582912.0f; __asm__("" : "+v"(r));
        __sg_i n = __builtin_bit_cast(__sg_i, r) - 0x4B400000;
        __sg_f f = x - (r - 12582912.0f), p = 0.000153592089f * f + 0.0013392627f;
        p = __sg_mul(p, f) + 0.00961838476f; p = __sg_mul(p, f) + 0.0555034727f; p = __sg_mul(p, f) + 0.240226448f;
        p = __sg_mul(p, f) + 0.693147182f; p = __sg_mul(p, f) + 1.0f; __asm__("" : "+v"(p));
        return __builtin_bit_cast(__sg_f, __builtin_bit_cast(__sg_i, p) + (n << 23));
      }
      static inline __sg_f __sg_recip(__sg_f x) {
        __sg_f y = __builtin_bit_cast(__sg_f, 0x7EF311C7 - __builtin_bit_cast(__sg_i, x));
        for (int k = 0; k < 3; k++) y = __sg_mul(y, 2.0f - __sg_mul(x, y));
        return y;
      }
      static inline float __sg_exp2_s(float x) {
        x = x < -126.0f ? -126.0f : x;
        float r = x + 12582912.0f; int n; __builtin_memcpy(&n, &r, 4); n -= 0x4B400000;
        float f = x - (r - 12582912.0f), p = 0.000153592089f;
        p = p * f + 0.0013392627f; p = p * f + 0.00961838476f; p = p * f + 0.0555034727f; p = p * f + 0.240226448f;
        p = p * f + 0.693147182f; p = p * f + 1.0f;
        int b; __builtin_memcpy(&b, &p, 4); b += n << 23; __builtin_memcpy(&p, &b, 4); return p;
      }
      /* out[g, :] = softmax(in[g, :]) for G groups of R = 2, 4 or 8 contiguous floats, this thread's slice of the blocks of 32 groups:
         the block's R vectors dealt (vdeal, log2 R levels) so that vector j holds one element of every group, the softmax lane-wise
         across them, shuffled back (vshuff). in / out 128-byte aligned; the groups past the last whole block scalar, on thread 0 */
      static void __softmax_grp(float* out, const float* in, int t, int nt, int G, int R) {
        int nb = G / 32, b0 = (int)((long)nb * t / nt), b1 = (int)((long)nb * (t + 1) / nt), lv = R == 8 ? 3 : R == 4 ? 2 : 1;
        for (int b = b0; b < b1; b++) {
          HVX_Vector v[8], w[8];
          for (int k = 0; k < R; k++) v[k] = ((const HVX_Vector*)(in + (long)b * 32 * R))[k];
          for (int l = 0; l < lv; l++) {
            for (int i = 0; i < R / 2; i++) {
              HVX_VectorPair d = Q6_W_vdeal_VVR(v[2 * i + 1], v[2 * i], -4);
              w[i] = Q6_V_lo_W(d), w[R / 2 + i] = Q6_V_hi_W(d);
            }
            for (int k = 0; k < R; k++) v[k] = w[k];
          }
          __sg_f m = (__sg_f)v[0];
          for (int k = 1; k < R; k++) m = __builtin_elementwise_max(m, (__sg_f)v[k]);
          __sg_f s = (__sg_f)(0.0f);
          for (int k = 0; k < R; k++) { __sg_f e = __sg_exp2(__sg_mul((__sg_f)v[k] - m, (__sg_f)(1.44269504f))); v[k] = (HVX_Vector)e; s = s + e; }
          __sg_f inv = __sg_recip(s);
          for (int k = 0; k < R; k++) v[k] = (HVX_Vector)__sg_mul((__sg_f)v[k], inv);
          for (int l = 0; l < lv; l++) {
            for (int i = 0; i < R / 2; i++) {
              HVX_VectorPair d = Q6_W_vshuff_VVR(v[R / 2 + i], v[i], -4);
              w[2 * i] = Q6_V_lo_W(d), w[2 * i + 1] = Q6_V_hi_W(d);
            }
            for (int k = 0; k < R; k++) v[k] = w[k];
          }
          for (int k = 0; k < R; k++) ((HVX_Vector*)(out + (long)b * 32 * R))[k] = v[k];
        }
        if (t != 0) return;
        for (int g = nb * 32; g < G; g++) {
          const float* x = in + (long)g * R; float* y = out + (long)g * R, m = x[0], s = 0.f;
          for (int k = 1; k < R; k++) m = x[k] > m ? x[k] : m;
          for (int k = 0; k < R; k++) { y[k] = __sg_exp2_s((x[k] - m) * 1.44269504f); s += y[k]; }
          for (int k = 0; k < R; k++) y[k] /= s;
        }
      }
    C

    # float trunc without libm (a format with %s)
    TRUNCF = <<~'C'.chomp
      ({union{float f;unsigned u;} _v={(%s)}; int _e=(int)((_v.u>>23)&255u)-127; _v.u&=_e<0?0x80000000u:(_e<23?~((1u<<(23-_e))-1u):0xffffffffu); _v.f;})
    C

    # scalar float compare kept a predicate (a format with %s)
    FCMP = <<~'C'.chomp
      ({_Bool _c=(%s); __asm__("" : "+r"(_c)); _c;})
    C

    # test/external/dsp/hand/attn/attn_softmax.h
    ATTN_SOFTMAX_H = <<~'C'
      /* softmax rows of attention scores held in VTCM in the HMX tile layout (no HMX here: also run from the HVX thread pool) */
      #include <hexagon_types.h>
      #include <hvx_hexagon_protos.h>
      #ifndef HA_W
      #define HA_W 2
      #endif
      #define __HA_H(q) Q6_Vhf_equals_Vqf16(q)
      static inline HVX_Vector __ha_hsplat(float f) { union { __fp16 h; short s; } u; u.h = (__fp16)f; return Q6_Vh_vsplat_R(u.s); }
      static inline HVX_Vector __ha_ssplat(float f) { union { float f; int i; } u; u.f = f; return Q6_V_vsplat_R(u.i); }
      /* 1 / x (sf, x >= 1): the bit-trick estimate + 3 Newton steps in qf32 */
      static inline HVX_Vector __ha_recip(HVX_Vector x) {
        HVX_Vector y = Q6_Vw_vsub_VwVw(Q6_V_vsplat_R(0x7EF311C7), x), two = __ha_ssplat(2.f);
        for (int k = 0; k < 3; k++) y = Q6_Vsf_equals_Vqf32(Q6_Vqf32_vmpy_VsfVsf(y, Q6_Vsf_equals_Vqf32(Q6_Vqf32_vsub_VsfVsf(two, Q6_Vsf_equals_Vqf32(Q6_Vqf32_vmpy_VsfVsf(x, y))))));
        return y;
      }
      /* n (1..64) halfwords from p, any alignment, in the low lanes (the rest: whatever follows in memory): aligned loads of only
         the 128-byte blocks holding those n, joined by valign -- unlike an unaligned vector load it never touches a block with
         nothing of them (the end of a buffer) */
      static inline HVX_Vector __ha_ldu(const __fp16* p, int n) {
        unsigned a = (unsigned)p & ~127u, e = ((unsigned)p + 2 * n - 1) & ~127u;
        HVX_Vector v0 = *(const HVX_Vector*)a, v1 = e != a ? *(const HVX_Vector*)(a + 128) : v0;
        return Q6_V_valign_VVR(v1, v0, (int)(unsigned)p);
      }
      /* softmax over the nt tiles (32 keys each) of one 32-query block st, row pairs [r0, r1), in place: e = 2^((x - max) log2(e) + 7) in hf
         (2^n by the 1536.0 magic number, 2^-g by a degree-4 polynomial kept in qf16), lanes below 2^-13 zeroed (the keys from `valid`
         in the last tile among them), HA_W tiles in lockstep; then P * 128 = e * (128 / row sum) (sums in qf32): it stays normal in
         hf and sums to 128 per row, so P @ v's fp16 output can't overflow (the 1 / 128 is the caller's). Tile layout: a vector is one
         row pair, rows 2r / 2r+1 on the even / odd lanes */
      static void __ha_softmax_rows(__fp16* st, int nt, int valid, int r0, int r1) {
        const HVX_Vector lo = __ha_hsplat(-13.f), l2e = __ha_hsplat(1.44269504f), seven = __ha_hsplat(7.f), magic = Q6_Vh_vsplat_R(0x6600),
                         k128 = __ha_ssplat(128.f), c4 = __ha_hsplat(0.00961813f), c3 = __ha_hsplat(-0.0555041f), c2 = __ha_hsplat(0.2402265f),
                         c1 = __ha_hsplat(-0.6931472f), c0 = __ha_hsplat(1.f), one = Q6_Vh_vsplat_R(0x3C00), zero = Q6_V_vzero(),
                         neg = Q6_Vh_vsplat_R((short)0xF753);
        const HVX_VectorPred keymask = Q6_Q_vsetq_R(4 * valid);  /* the last key tile's valid columns: lanes < 2 * valid */
        for (int r = r0; r < r1; r++) {
          HVX_Vector* S = (HVX_Vector*)st + r;  /* tile j's row pair r: S[16 * j] */
          if (valid < 32) S[16 * (nt - 1)] = Q6_V_vmux_QVV(keymask, S[16 * (nt - 1)], neg);
          HVX_Vector m = S[0];
          for (int j = 1; j < nt; j++) m = Q6_Vhf_vmax_VhfVhf(m, S[16 * j]);
          for (int sh = 64; sh >= 4; sh >>= 1) m = Q6_Vhf_vmax_VhfVhf(m, Q6_V_vror_VR(m, sh));  /* same-parity lanes: each row */
          HVX_Vector a0 = zero, a1 = zero;
          for (int j0 = 0; j0 < nt; j0 += HA_W) {
            HVX_Vector x[HA_W], n[HA_W], g[HA_W], p[HA_W];
            HVX_VectorPred keep[HA_W];
            int c = nt - j0 < HA_W ? nt - j0 : HA_W;
            for (int i = 0; i < HA_W; i++) {
              HVX_Vector sv = i < c ? S[16 * (j0 + i)] : m;
              x[i] = __HA_H(Q6_Vqf16_vadd_Vqf16Vhf(Q6_Vqf16_vmpy_Vqf16Vhf(Q6_Vqf16_vsub_VhfVhf(sv, m), l2e), seven));  /* finite: x - max >= -30000 */
              keep[i] = Q6_Q_vcmp_gt_VhfVhf(x[i], lo);
              x[i] = Q6_Vhf_vmax_VhfVhf(x[i], lo);
            }
            for (int i = 0; i < HA_W; i++) {
              HVX_Vector rr = __HA_H(Q6_Vqf16_vadd_VhfVhf(x[i], magic));
              n[i] = Q6_Vh_vsub_VhVh(rr, magic);
              g[i] = Q6_Vqf16_vsub_Vqf16Vhf(Q6_Vqf16_vsub_VhfVhf(rr, magic), x[i]);  /* qf16 */
            }
            for (int i = 0; i < HA_W; i++) p[i] = Q6_Vqf16_vadd_Vqf16Vhf(Q6_Vqf16_vmpy_Vqf16Vhf(g[i], c4), c3);
            for (int i = 0; i < HA_W; i++) p[i] = Q6_Vqf16_vadd_Vqf16Vhf(Q6_Vqf16_vmpy_Vqf16Vqf16(p[i], g[i]), c2);
            for (int i = 0; i < HA_W; i++) p[i] = Q6_Vqf16_vadd_Vqf16Vhf(Q6_Vqf16_vmpy_Vqf16Vqf16(p[i], g[i]), c1);
            for (int i = 0; i < HA_W; i++) p[i] = Q6_Vqf16_vadd_Vqf16Vhf(Q6_Vqf16_vmpy_Vqf16Vqf16(p[i], g[i]), c0);
            for (int i = 0; i < c; i++) {
              HVX_Vector e = Q6_V_vmux_QVV(keep[i], Q6_Vh_vadd_VhVh(__HA_H(p[i]), Q6_Vh_vasl_VhR(n[i], 10)), zero);
              S[16 * (j0 + i)] = e;
              HVX_VectorPair w = Q6_Wqf32_vmpy_VhfVhf(e, one);  /* lo: row 2r's 32 lanes, hi: row 2r+1's */
              a0 = Q6_Vqf32_vadd_Vqf32Vqf32(a0, Q6_V_lo_W(w)), a1 = Q6_Vqf32_vadd_Vqf32Vqf32(a1, Q6_V_hi_W(w));
            }
          }
          for (int sh = 64; sh >= 4; sh >>= 1)
            a0 = Q6_Vqf32_vadd_Vqf32Vqf32(a0, Q6_V_vror_VR(a0, sh)), a1 = Q6_Vqf32_vadd_Vqf32Vqf32(a1, Q6_V_vror_VR(a1, sh));
          /* e <= 2^7 and sum >= 2^7: P * 128 = e * (128 / sum) stays normal in hf and sums to 128 per row, so P @ v's fp16 output
             can't overflow; the 1 / 128 is the output conversion's. The per-row factors interleaved by the qf32 -> hf narrowing */
          HVX_Vector f0 = Q6_Vqf32_vmpy_VsfVsf(__ha_recip(Q6_Vsf_equals_Vqf32(a0)), k128), f1 = Q6_Vqf32_vmpy_VsfVsf(__ha_recip(Q6_Vsf_equals_Vqf32(a1)), k128);
          HVX_Vector f = Q6_Vhf_equals_Wqf32(Q6_W_vcombine_VV(f1, f0));
          for (int j = 0; j < nt; j++) S[16 * j] = __HA_H(Q6_Vqf16_vmpy_VhfVhf(S[16 * j], f));
        }
      }
      /* the pool's share of a head's softmax (nn/onnx.py _hmx_attn_dsp, split form): nb query blocks, block b's nt tiles at VTCM + 256 KB +
         64 KB * b (the address from tok_in, which the HMX call that computed S wrote there; no HMX reference may appear in this file: the graph
         emitter runs a kernel mentioning one under the HMX lock, off the pool), this thread's slice of the nb * 16 row pairs; tok_out = tok_in */
      static void __attn_sm_vtcm(int* tok_out, const int* tok_in, int t, int nthr, int nb, int nt, int valid) {
        unsigned char* vt = (unsigned char*)tok_in[0];
        int total = nb * 16, u0 = total * t / nthr, u1 = total * (t + 1) / nthr;
        for (int u = u0; u < u1;) {
          int b = u / 16, r = u % 16, e = (b + 1) * 16 < u1 ? 16 : u1 - b * 16;
          __ha_softmax_rows((__fp16*)(vt + 262144 + 65536 * b), nt, valid, r, e);
          u = b * 16 + e;
        }
        if (t == 0) tok_out[0] = tok_in[0];
      }
    C

    # test/external/dsp/hand/attn/hmx_attn.h
    HMX_ATTN_H = <<~'C'
      /* the HMX side of the hand attention kernels (nn/onnx.py _hmx_attn_dsp); needs attn_softmax.h before it */
      extern unsigned char* __hmx_vtcm;
      static inline void __ha_hmx_init(unsigned char* vt) {
        for (int j = 0; j < 64; j++) ((unsigned*)vt)[j] = 0;
        __asm__ volatile("bias = mxmem(%0)" :: "r"(vt) : "memory");
        __asm__ volatile("mxmem(%0,%1):after.hf = acc" :: "r"(vt + 2048), "r"(0) : "memory");  /* clear the accumulator */
      }
      /* head h's k^T tiles (weight: rows d, columns keys 32j..; row pair r = rows 2r, 2r+1 at column 32j interleaved) from k^T rows of
         N keys (unpadded: the last tile's columns from N on are whatever follows, and the softmax masks those keys out) and v tiles
         (weight: rows keys, columns d; keys 2r, 2r+1 are one aligned 128-byte vector, shuffled; v zero-padded to Np rows) */
      static inline void __ha_pack_kv(__fp16* ktt, __fp16* vtt, const __fp16* kh, const __fp16* vh, int N, int Np) {
        for (int j = 0; j < Np / 32; j++)
          for (int r = 0; r < 16; r++) {
            int n = N - 32 * j < 32 ? N - 32 * j : 32;
            ((HVX_Vector*)(ktt + 1024 * j))[r] =
                Q6_V_lo_W(Q6_W_vshuff_VVR(__ha_ldu(kh + (2 * r + 1) * N + 32 * j, n), __ha_ldu(kh + 2 * r * N + 32 * j, n), -2));
            ((HVX_Vector*)(vtt + 1024 * j))[r] = Q6_Vh_vshuff_Vh(((const HVX_Vector*)(vh + 1024 * j))[r]);
          }
      }
      /* P @ v for one 32-query block (P: nt activation tiles at st, v: at vtt) -> out rows m0.. (< M) of a (M, 32) float matrix */
      static inline void __ha_pv(float* out, __fp16* st, __fp16* vtt, __fp16* ot, int nt, int m0, int M) {
        const HVX_Vector one = Q6_Vh_vsplat_R(0x3C00), k1_128 = __ha_ssplat(1.f / 128.f);
        for (int k0 = 0; k0 < nt; k0 += 32) {
          int n = nt - k0 < 32 ? nt - k0 : 32;
          __asm__ volatile("{ activation.hf = mxmem(%0,%1):deep\n weight.hf = mxmem(%2,%3) }" :: "r"(st + 1024 * k0), "r"(n * 2048 - 1),
                           "r"(vtt + 1024 * k0), "r"(n * 2048 - 1) : "memory");
        }
        __asm__ volatile("mxmem(%0,%1):after.hf = acc" :: "r"(ot), "r"(0) : "memory");
        for (int r = 0; r < 16 && m0 + 2 * r < M; r++) {
          HVX_VectorPair w = Q6_Wqf32_vmpy_VhfVhf(((HVX_Vector*)ot)[r], one);  /* lo: row 2r, hi: row 2r+1 */
          float* o = out + (long)(m0 + 2 * r) * 32;
          *(HVX_UVector*)o = Q6_Vsf_equals_Vqf32(Q6_Vqf32_vmpy_VsfVsf(Q6_Vsf_equals_Vqf32(Q6_V_lo_W(w)), k1_128));
          if (m0 + 2 * r + 1 < M) *(HVX_UVector*)(o + 32) = Q6_Vsf_equals_Vqf32(Q6_Vqf32_vmpy_VsfVsf(Q6_Vsf_equals_Vqf32(Q6_V_hi_W(w)), k1_128));
        }
      }
      /* S = q k^T for one 32-query block (q rows m0.. of a (Mp, 32) matrix) -> nt tiles at st */
      static inline void __ha_s(__fp16* st, __fp16* qt, __fp16* ktt, const __fp16* qh, int nt, int m0) {
        for (int r = 0; r < 16; r++) ((HVX_Vector*)qt)[r] = Q6_Vh_vshuff_Vh(((const HVX_Vector*)(qh + 32 * m0))[r]);
        for (int j = 0; j < nt; j++) {
          __asm__ volatile("{ activation.hf = mxmem(%0,%1):deep\n weight.hf = mxmem(%2,%3) }" :: "r"(qt), "r"(2047), "r"(ktt + 1024 * j), "r"(2047) : "memory");
          __asm__ volatile("mxmem(%0,%1):after.hf = acc" :: "r"(st + 1024 * j), "r"(0) : "memory");
        }
      }
      /* fused attention on the HMX, one call: out (H, M, 32) float = softmax(q k^T) v per head, from q (H, Mp, 32), kt (H, 32, N), v
         (H, Np, 32) half, q and v zero-padded to whole 32-row tiles (Mp, Np = N rounded up to 32, Np <= 1024), the keys from N on
         masked out. Per head the k^T and v tiles are packed into VTCM once; per 32-query block S = q k^T goes to VTCM tiles (HMX), the softmax
         runs on them in place (HVX), and those tiles are P @ v's activation tiles as they are (one :deep span). Nothing between the two
         products leaves VTCM. VTCM (one 256 KB window): bias table @0, out tile @2 KB, q tile @4 KB, k^T @8 KB, v @72 KB, S/P @136 KB */
      static void __hmx_attn(float* out, const __fp16* q, const __fp16* kt, const __fp16* v, int H, int M, int Mp, int N, int Np) {
        unsigned char* vt = __hmx_vtcm;
        __fp16 *ot = (__fp16*)(vt + 2048), *qt = (__fp16*)(vt + 4096), *ktt = (__fp16*)(vt + 8192), *vtt = (__fp16*)(vt + 73728),
               *st = (__fp16*)(vt + 139264);
        const int nt = Np / 32;
        __ha_hmx_init(vt);
        for (int h = 0; h < H; h++) {
          __ha_pack_kv(ktt, vtt, kt + (long)h * 32 * N, v + (long)h * Np * 32, N, Np);
          for (int m0 = 0; m0 < M; m0 += 32) {
            __ha_s(st, qt, ktt, q + (long)h * Mp * 32, nt, m0);
            __ha_softmax_rows(st, nt, N - 32 * (nt - 1), 0, 16);
            __ha_pv(out + (long)h * M * 32, st, vtt, ot, nt, m0, M);
          }
        }
      }
      /* the split form, per head h, for the softmax on the HVX thread pool (__attn_sm_vtcm) between two HMX calls: S of every query
         block into VTCM (block b at 256 KB + 64 KB * b: no :deep span crosses a 256 KB window), tok[0] = the VTCM address. `dep`: the
         previous head's output, read by nothing, so this call runs after it (the VTCM is reused) */
      static void __hmx_attn_s(int* tok, const __fp16* q, const __fp16* kt, const __fp16* v, const float* dep, int h, int M, int Mp, int N, int Np) {
        unsigned char* vt = __hmx_vtcm;
        (void)dep;
        __ha_hmx_init(vt);
        __ha_pack_kv((__fp16*)(vt + 8192), (__fp16*)(vt + 73728), kt + (long)h * 32 * N, v + (long)h * Np * 32, N, Np);
        for (int m0 = 0; m0 < M; m0 += 32)
          __ha_s((__fp16*)(vt + 262144 + 65536 * (m0 / 32)), (__fp16*)(vt + 4096), (__fp16*)(vt + 8192), q + (long)h * Mp * 32, Np / 32, m0);
        tok[0] = (int)vt;
      }
      /* ...and P @ v of every block -> out (M, 32) float, this head's */
      static void __hmx_attn_pv(float* out, const int* tok, int M, int Np) {
        unsigned char* vt = (unsigned char*)tok[0];
        __ha_hmx_init(vt);
        for (int m0 = 0; m0 < M; m0 += 32)
          __ha_pv(out, (__fp16*)(vt + 262144 + 65536 * (m0 / 32)), (__fp16*)(vt + 73728), (__fp16*)(vt + 2048), Np / 32, m0, M);
      }
    C

    # the template of _hmx_wmma_helper (@NAME@, @VT@)
    HMX_WMMA_TEMPLATE = <<~'C'.chomp
      #ifndef HMX_IDX
      #define HMX_IDX(i, j) (64 * ((i) / 2) + 2 * (j) + ((i) % 2))
      #endif
      #ifdef HMX_REF
      /* bit-level fp16 <-> double (the freestanding qemu link has no __extendhfsf2/__truncdfhf2) */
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
      static inline @VT@ __@NAME@(@VT@ a, @VT@ b, @VT@ c) {
        unsigned short A[1024], B[1024], C[1024], D[1024];
        __builtin_memcpy(A, &a, 2048); __builtin_memcpy(B, &b, 2048); __builtin_memcpy(C, &c, 2048);
        for (int m = 0; m < 32; m++) for (int n = 0; n < 32; n++) {
          double s = __hmx_h2d(C[HMX_IDX(m, n)]);
          for (int k = 0; k < 32; k++) s += __hmx_h2d(A[HMX_IDX(m, k)]) * __hmx_h2d(B[HMX_IDX(k, n)]);
          D[HMX_IDX(m, n)] = __hmx_d2h(s);
        }
        @VT@ d; __builtin_memcpy(&d, D, 2048); return d;
      }
      #else
      extern unsigned char* __hmx_vtcm;
      extern unsigned int __hmx_gen;  /* bumped by the runtime whenever __hmx_vtcm is (re)acquired */
      static inline @VT@ __@NAME@(@VT@ a, @VT@ b, @VT@ c) {
        unsigned short* v = (unsigned short*)__hmx_vtcm;  /* act [C, A] | weight [I, B] | out | table */
        static unsigned int init = 0;
        if (init != __hmx_gen) {
          for (int i = 0; i < 1024; i++) v[2048 + i] = 0;
          for (int k = 0; k < 32; k++) v[2048 + HMX_IDX(k, k)] = 0x3c00;  /* fp16 1.0 */
          for (int j = 0; j < 64; j++) ((unsigned int*)(v + 5120))[j] = 0;  /* zero bias */
          init = __hmx_gen;
        }
        *(@VT@*)v = c; *(@VT@*)(v + 1024) = a; *(@VT@*)(v + 3072) = b;  /* plain vector stores (no libc memcpy on the skel) */
        __asm__ volatile("bias = mxmem(%0)" :: "r"(v + 5120) : "memory");
        __asm__ volatile("{ activation.hf = mxmem(%0,%1):deep\n weight.hf = mxmem(%2,%3) }" :: "r"(v), "r"(4095), "r"(v + 2048), "r"(4095) : "memory");
        __asm__ volatile("mxmem(%0,%1):after.hf = acc" :: "r"(v + 4096), "r"(0) : "memory");
        return *(@VT@*)(v + 4096);
      }
      #endif
    C

    # the template of _hmx_i8_wmma_helper (@NAME@, @VA@, @VB@, @VC@)
    HMX_I8_WMMA_TEMPLATE = <<~'C'.chomp
      #pragma clang diagnostic ignored "-Wunused-variable"
      #ifdef HMX_REF
      static inline @VC@ __@NAME@(@VA@ a, @VB@ b, @VC@ c) {
        unsigned char A[2048]; signed char B[1024]; int C[2048];
        __builtin_memcpy(A, &a, 2048); __builtin_memcpy(B, &b, 1024); __builtin_memcpy(C, &c, 8192);
        for (int m = 0; m < 64; m++) for (int n = 0; n < 32; n++) {
          int s = C[32 * m + n];
          for (int k = 0; k < 32; k++) s += (int)A[32 * m + k] * (int)B[128 * (k / 4) + 4 * n + k % 4];
          C[32 * m + n] = s;
        }
        @VC@ d; __builtin_memcpy(&d, C, 8192); return d;
      }
      #else
      extern unsigned char* __hmx_vtcm;
      static inline @VC@ __@NAME@(@VA@ a, @VB@ b, @VC@ c) {
        unsigned char* v = __hmx_vtcm;  /* act @0 | weight @2K | table x4 @4K (256-byte aligned, 64-bit words) | planes @8K */
        unsigned int* t = (unsigned int*)(v + 4096);
        static const unsigned short sc[4] = {0x6000, 0x4000, 0x2000, 0x0800};
        for (int p = 0; p < 4; p++) for (int j = 0; j < 32; j++) { t[64 * p + j] = sc[p]; t[64 * p + 32 + j] = 0; }
        *(@VA@*)v = a; *(@VB@*)(v + 2048) = b;
        __asm__ volatile("{{ activation.ub = mxmem(%0,%1):cm\n weight.b = mxmem(%2,%3) }}" :: "r"(v), "r"(0x7ff), "r"(v + 2048), "r"(0x3ff) : "memory");
        for (int p = 0; p < 4; p++) {
          __asm__ volatile("bias = mxmem2(%0)" :: "r"(t + 64 * p) : "memory");
          if (p < 3) __asm__ volatile("mxmem(%0,%1):after:retain:cm.ub = acc" :: "r"(v + 8192 + 2048 * p), "r"(0) : "memory");
          else __asm__ volatile("mxmem(%0,%1):after:cm.ub = acc" :: "r"(v + 8192 + 2048 * p), "r"(0) : "memory");
        }
        const unsigned char* P = v + 8192;
        int D[2048] __attribute__((aligned(128)));
        for (int i = 0; i < 2048; i++) D[i] = (int)((unsigned)P[i] | (unsigned)P[2048 + i] << 8 | (unsigned)P[4096 + i] << 16 | (unsigned)P[6144 + i] << 24);
        return *(@VC@*)D + c;
      }
      #endif
    C
  end
end
