# frozen_string_literal: true
# The HVX kernels onnx_dsp.rb gives the ops of a decoder layer besides the int4 GEMM (docs/notes/uop-onnx-dsp.md): fused
# elementwise expressions with broadcasting, batched MatMul (with a fused elementwise epilogue), RMSNormalization,
# RotaryEmbedding, Softmax, Transpose / Split copies, ArgMax and Cast. Each generator takes the shapes (and constants) and
# returns [name, C source, threads]; the kernel's parameters are its buffers, output first, as
# `float* restrict data<j>_<elements>` (the form dsp_graph.rb scans), then `const int core` when it runs on the thread pool.
#
# Values are float32. The code is C over clang's ext_vector_type(32) floats (one 128-byte HVX vector), which hexagon-clang
# lowers to HVX (v68: qf32 arithmetic); loads and stores go through an unaligned vector type, since views (a Split's slices, a
# row of a reshaped value) need not start on 128 bytes. HVX has no float division, square root or exp, so:
#   - exp (qexp_s): 2^n * p(r), n = round(x / ln 2) by the 1.5 * 2^23 rounding trick (its bits give n as an integer), r = x - n ln 2 in
#     two parts, p a degree-7 Taylor polynomial (relative error < 2e-7 on |r| <= ln 2 / 2); x clamped to [-87, 88];
#   - 1 / d (qrecip_q): the 0x7EF311C7 bit estimate and three Newton steps (< 1e-7 relative error for normal d);
#   - 1 / sqrt(s): the 0x5F3759DF estimate and four Newton steps, on a vector.
# Horizontal sums and maxima fold the vector in halves (shuffles), so a row's reduction stays in vector registers.
#
# Threads: a kernel's work is a count of independent units (rows, row tiles); with `threads` t > 0 each pool thread `core`
# takes a contiguous share of them (dsp_graph.rb's G_PARALLEL slices).
require "digest"

module UopGen
  module OnnxDSPOps
    class Error < StandardError; end

    POOL = 4
    THREAD_MIN = 8192 # elements of work below which a kernel stays on the graph thread

    PRELUDE = <<~C
      #include <hexagon_types.h>
      #include <hvx_hexagon_protos.h>
      typedef float vf __attribute__((ext_vector_type(32)));
      typedef int vi __attribute__((ext_vector_type(32)));
      typedef float vfu __attribute__((ext_vector_type(32), aligned(4)));
      #define LD(p) (*(const vfu*)(p))
      #define ST(p, v) (*(vfu*)(p) = (v))
      #define STA(p, v) (*(vf*)(p) = (v))
      static inline vf vsplat(float x) { return (vf)x; }
      /* qf32 accumulation (v68): a multiply of two IEEE vectors and an add to a qf32 accumulator, converted once at the end */
      static inline HVX_Vector qsplat(float x) { union { float f; int i; } c = {x}; return Q6_V_vsplat_R(c.i); }
      #define QFMA(acc, a, b) (acc = Q6_Vqf32_vadd_Vqf32Vqf32(acc, Q6_Vqf32_vmpy_VsfVsf(a, b)))
      #define QF(acc) ((vf)Q6_Vsf_equals_Vqf32(acc))
      static inline HVX_Vector q_of(HVX_Vector x) { return Q6_Vqf32_vadd_VsfVsf(x, Q6_V_vzero()); }
      static inline HVX_Vector s_of(HVX_Vector q) { return Q6_Vsf_equals_Vqf32(q); }
      static inline HVX_Vector sneg(HVX_Vector x) { return Q6_V_vxor_VV(x, Q6_V_vsplat_R(0x80000000)); }
      /* exp of an IEEE vector, as qf32 (vexp's method): every multiply takes IEEE operands (v68's qf32 vmpy loses precision on
       * the unnormalized results of a qf32 add or subtract), so a sum is converted (normalized) before it is multiplied */
      #define QMAC(p, r, c) Q6_Vqf32_vadd_Vqf32Vsf(Q6_Vqf32_vmpy_VsfVsf(s_of(p), r), qsplat(c))
      static inline HVX_Vector qexp_s(HVX_Vector xs) {
        vf xv = __builtin_elementwise_min(__builtin_elementwise_max((vf)xs, vsplat(-87.0f)), vsplat(88.0f));
        HVX_Vector x = (HVX_Vector)xv;
        const HVX_Vector magic = qsplat(12582912.0f);
        HVX_Vector t = s_of(Q6_Vqf32_vadd_Vqf32Vsf(Q6_Vqf32_vmpy_VsfVsf(x, qsplat(1.44269504088896341f)), magic));
        HVX_Vector n = Q6_Vw_vsub_VwVw(t, magic);
        HVX_Vector nf = s_of(Q6_Vqf32_vsub_VsfVsf(t, magic));
        HVX_Vector r = Q6_Vqf32_vsub_VsfVsf(x, s_of(Q6_Vqf32_vmpy_VsfVsf(nf, qsplat(0.693145751953125f))));
        r = s_of(Q6_Vqf32_vsub_Vqf32Vsf(r, s_of(Q6_Vqf32_vmpy_VsfVsf(nf, qsplat(1.42860682030941723212e-6f)))));
        HVX_Vector p = q_of(qsplat(1.0f / 5040.0f));
        p = QMAC(p, r, 1.0f / 720.0f);
        p = QMAC(p, r, 1.0f / 120.0f);
        p = QMAC(p, r, 1.0f / 24.0f);
        p = QMAC(p, r, 1.0f / 6.0f);
        p = QMAC(p, r, 0.5f);
        p = QMAC(p, r, 1.0f);
        p = QMAC(p, r, 1.0f);
        HVX_Vector sc = Q6_Vw_vasl_VwR(Q6_Vw_vadd_VwVw(n, Q6_V_vsplat_R(127)), 23);
        return Q6_Vqf32_vmpy_VsfVsf(s_of(p), sc);
      }
      /* 1 / d of a qf32 vector, as qf32 (vrecip's method; the same normalization before each multiply) */
      static inline HVX_Vector qrecip_q(HVX_Vector dq) {
        HVX_Vector d = s_of(dq);
        HVX_Vector y = Q6_Vw_vsub_VwVw(Q6_V_vsplat_R(0x7EF311C7), d);
        for (int i = 0; i < 3; i++)
          y = s_of(Q6_Vqf32_vmpy_VsfVsf(y, s_of(Q6_Vqf32_vsub_VsfVsf(qsplat(2.0f), s_of(Q6_Vqf32_vmpy_VsfVsf(d, y))))));
        return q_of(y);
      }
      static inline vf vrsqrt(vf s) {
        vf y = (vf)((vi)0x5F3759DF - ((vi)s >> 1));
        for (int i = 0; i < 4; i++) y = y * (vsplat(1.5f) - vsplat(0.5f) * s * y * y);
        return y;
      }
      /* every lane = the sum (max) of v's lanes */
      #define FOLD(v, OP) do { \\
          v = OP(v, __builtin_shufflevector(v, v, 16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15)); \\
          v = OP(v, __builtin_shufflevector(v, v, 8,9,10,11,12,13,14,15,0,1,2,3,4,5,6,7,24,25,26,27,28,29,30,31,16,17,18,19,20,21,22,23)); \\
          v = OP(v, __builtin_shufflevector(v, v, 4,5,6,7,0,1,2,3,12,13,14,15,8,9,10,11,20,21,22,23,16,17,18,19,28,29,30,31,24,25,26,27)); \\
          v = OP(v, __builtin_shufflevector(v, v, 2,3,0,1,6,7,4,5,10,11,8,9,14,15,12,13,18,19,16,17,22,23,20,21,26,27,24,25,30,31,28,29)); \\
          v = OP(v, __builtin_shufflevector(v, v, 1,0,3,2,5,4,7,6,9,8,11,10,13,12,15,14,17,16,19,18,21,20,23,22,25,24,27,26,29,28,31,30)); \\
        } while (0)
      #define VADD(a, b) ((a) + (b))
      #define VMAX(a, b) __builtin_elementwise_max(a, b)
      static inline vf vsum(vf v) { FOLD(v, VADD); return v; }
      static inline vf vmaxall(vf v) { FOLD(v, VMAX); return v; }
    C

    def self.fmt(x)
      x = x.to_f
      return(x.positive? ? "__builtin_inff()" : "-__builtin_inff()") if x.infinite?

      s = format("%.9g", x)
      s = "#{s}.0" unless s.match?(/[.eE]/)
      "#{s}f"
    end

    def self.threads(units, work)
      return 0 if work < THREAD_MIN || units < 2

      [POOL, units].min
    end

    # a kernel's source: the prelude, `noinline` signature over its buffers (out first, then the core id when threaded) and
    # a loop over this thread's units u (`unit` is the C of one unit); the name gets the hash of the source
    def self.kernel(base, params, units, unit, threads: 0, pre: "")
      sig = params.each_with_index.map do |(ty, n), j|
        "#{ty}* restrict __attribute__((align_value(4))) data#{j}_#{n}"
      end
      sig << "const int core" if threads.positive?
      range = if threads.positive?
                per = (units + threads - 1) / threads
                "  const int lo = core * #{per}, hi = lo + #{per} < #{units} ? lo + #{per} : #{units};\n"
              else
                "  const int lo = 0, hi = #{units};\n"
              end
      body = "#{pre}#{range}  for (int u = lo; u < hi; u++) {\n#{unit.gsub(/^/, "    ")}\n  }\n"
      core = "#{PRELUDE}\n__attribute__((noinline)) void KNAME(#{sig.join(", ")}) {\n#{body}}\n"
      name = "#{base}_#{Digest::SHA256.hexdigest(core)[0, 8]}"
      [name, core.sub("KNAME", name), threads]
    end

    def self.strides(dims) = dims.each_index.map { |i| dims[(i + 1)..].reduce(1, :*) }

    # numpy broadcasting: the output shape of shapes
    def self.broadcast(*shapes)
      r = shapes.map(&:size).max
      ps = shapes.map { |s| [1] * (r - s.size) + s }
      (0...r).map do |i|
        ds = ps.map { |s| s[i] }.uniq - [1]
        raise Error, "shapes #{shapes.inspect} do not broadcast" if ds.size > 1

        ds.first || 1
      end
    end

    # strides of an input of shape s read at output index of shape out (0 along broadcast axes)
    def self.bstrides(s, out)
      ps = [1] * (out.size - s.size) + s
      st = strides(ps)
      ps.each_index.map { |i| ps[i] == 1 && out[i] != 1 ? 0 : st[i] }
    end

    # the offset of an operand at outer index u of outer dims (mixed radix), as C: sum of digit * stride
    def self.offset_c(u, outer, st)
      terms = []
      div = 1
      (outer.size - 1).downto(0) do |i|
        if !st[i].zero? && outer[i] != 1
          q = div == 1 ? u : "(#{u} / #{div})"
          terms << "#{i.zero? ? q : "(#{q} % #{outer[i]})"} * #{st[i]}"
        end
        div *= outer[i]
      end
      terms.empty? ? "0" : terms.join(" + ")
    end

    # ***** elementwise expressions *****
    # expr: a tree [:in, j] | [:const, x] | [:acc] (a matmul's accumulator) | [op, a, b] / [op, a] over op in :add :sub :mul
    # :div :neg :sigmoid

    # the expression as HVX qf32 arithmetic: [C, form], form :sf (an IEEE vector) or :qf (qf32); the operations convert only
    # where an operation needs IEEE input (exp's argument, the reciprocal's estimate). loads: vf expressions (IEEE), :acc a qf32
    # accumulator's name
    def self.q_expr(e, loads)
      sub = ->(x) { q_expr(x, loads) }
      qq = ->(c, f) { f == :qf ? c : "q_of(#{c})" }
      ss = ->(c, f) { f == :sf ? c : "s_of(#{c})" }
      case e[0]
      when :in then ["((HVX_Vector)(#{loads[e[1]]}))", :sf]
      when :acc then [loads[:acc], :qf]
      when :const then ["qsplat(#{fmt(e[1])})", :sf]
      when :add, :sub
        (a, fa), (b, fb) = sub.(e[1]), sub.(e[2])
        o = e[0] == :add ? "vadd" : "vsub"
        c = case [fa, fb]
            when %i[qf qf] then "Q6_Vqf32_#{o}_Vqf32Vqf32(#{a}, #{b})"
            when %i[qf sf] then "Q6_Vqf32_#{o}_Vqf32Vsf(#{a}, #{b})"
            when %i[sf sf] then "Q6_Vqf32_#{o}_VsfVsf(#{a}, #{b})"
            else e[0] == :add ? "Q6_Vqf32_vadd_Vqf32Vsf(#{b}, #{a})" : "Q6_Vqf32_vsub_Vqf32Vqf32(q_of(#{a}), #{b})"
            end
        [c, :qf]
      when :mul # (IEEE operands: see qexp_s)
        (a, fa), (b, fb) = sub.(e[1]), sub.(e[2])
        ["Q6_Vqf32_vmpy_VsfVsf(#{ss.(a, fa)}, #{ss.(b, fb)})", :qf]
      when :div
        (a, fa), (b, fb) = sub.(e[1]), sub.(e[2])
        ["Q6_Vqf32_vmpy_VsfVsf(#{ss.(a, fa)}, s_of(qrecip_q(#{qq.(b, fb)})))", :qf]
      when :max, :min
        (a, fa), (b, fb) = sub.(e[1]), sub.(e[2])
        ["((HVX_Vector)__builtin_elementwise_#{e[0]}((vf)#{ss.(a, fa)}, (vf)#{ss.(b, fb)}))", :sf]
      when :eq, :lt, :le, :gt, :ge # 1.0 or 0.0 (a boolean)
        (a, fa), (b, fb) = sub.(e[1]), sub.(e[2])
        o = { eq: "==", lt: "<", le: "<=", gt: ">", ge: ">=" }[e[0]]
        ["((HVX_Vector)((vi)((vf)#{ss.(a, fa)} #{o} (vf)#{ss.(b, fb)}) & (vi)vsplat(1.0f)))", :sf]
      when :where
        (c, fc), (a, fa), (b, fb) = sub.(e[1]), sub.(e[2]), sub.(e[3])
        m = "((vi)((vf)#{ss.(c, fc)} != vsplat(0.0f)))"
        ["((HVX_Vector)(((vi)(vf)#{ss.(a, fa)} & #{m}) | ((vi)(vf)#{ss.(b, fb)} & ~#{m})))", :sf]
      when :neg
        a, fa = sub.(e[1])
        [fa == :sf ? "sneg(#{a})" : "Q6_Vqf32_vsub_Vqf32Vqf32(Q6_V_vzero(), #{a})", fa]
      when :sigmoid
        a, fa = sub.(e[1])
        ["qrecip_q(Q6_Vqf32_vadd_Vqf32Vsf(qexp_s(sneg(#{ss.(a, fa)})), qsplat(1.0f)))", :qf]
      else raise Error, "elementwise op #{e[0]}"
      end
    end

    # q_expr's value as a vf (IEEE)
    def self.vf_expr(e, loads)
      c, f = q_expr(e, loads)
      f == :qf ? "((vf)s_of(#{c}))" : "((vf)(#{c}))"
    end

    # out = expr(inputs) over out's shape; vector along the last axis when it is a multiple of 32 and every input moves by 0
    # or 1 along it; otherwise one element at a time (a splat vector, its lane 0 stored)
    def self.elementwise(ins, out, expr)
      n = out.reduce(1, :*)
      st = ins.map { |s| bstrides(s, out) }
      inner = out.last || 1
      outer = out[0..-2] || []
      units = outer.reduce(1, :*)
      ost = strides(out)
      vec = (inner % 32).zero? && st.all? { |s| [0, 1].include?(s.last || 0) }
      unit = +""
      ins.each_index { |j| unit << "const float* in#{j} = data#{j + 1}_#{ins[j].reduce(1, :*)} + #{offset_c("u", outer, st[j])};\n" }
      unit << "float* o = data0_#{n} + #{offset_c("u", outer, ost)};\n"
      if vec
        loads = ins.each_index.map { |j| st[j].last.to_i.zero? ? "vsplat(in#{j}[0])" : "LD(in#{j} + k)" }
        # unrolled: one vector's exp / reciprocal is a long dependent chain of qf32 ops, and four independent ones interleave
        unit << "#pragma clang loop unroll_count(4)\n" if (inner % 128).zero?
        unit << "for (int k = 0; k < #{inner}; k += 32) ST(o + k, #{vf_expr(expr, loads)});"
      else
        loads = ins.each_index.map { |j| "vsplat(in#{j}[k * #{st[j].last.to_i}])" }
        unit << "for (int k = 0; k < #{inner}; k++) o[k] = #{vf_expr(expr, loads)}[0];"
      end
      kernel("nx_ew_#{out.join("x")}", [["float", n], *ins.map { |s| ["float", s.reduce(1, :*)] }], units, unit,
             threads: threads(units, n))
    end

    # ***** RMSNormalization over the last axis: y = x / sqrt(mean(x^2) + eps) * scale *****
    def self.rms_norm(rows, len, eps)
      raise Error, "RMSNormalization over #{len}: not a multiple of 32" unless (len % 32).zero?

      n = rows * len
      unit = <<~C.chomp
        const float* x = data1_#{n} + u * #{len};
        float* y = data0_#{n} + u * #{len};
        vf acc = vsplat(0.0f);
        for (int k = 0; k < #{len}; k += 32) { vf v = LD(x + k); acc += v * v; }
        vf s = vrsqrt(vsum(acc) * vsplat(#{fmt(1.0 / len)}) + vsplat(#{fmt(eps)}));
        for (int k = 0; k < #{len}; k += 32) ST(y + k, LD(x + k) * s * LD(data2_#{len} + k));
      C
      kernel("nx_rms_#{rows}x#{len}", [["float", n], ["float", n], ["float", len]], rows, unit, threads: threads(rows, n))
    end

    # ***** RotaryEmbedding (opset 23, interleaved 0, the whole head rotated): x [B, H, S, D], cos / sin [P, D / 2],
    # position_ids [B, S] int64; a unit is one (b, h, s) row *****
    def self.rotary(b, h, s, d, npos)
      half = d / 2
      raise Error, "RotaryEmbedding head size #{d}: half not a multiple of 32" unless (half % 32).zero?

      n = b * h * s * d
      unit = <<~C.chomp
        const int t = u % #{s}, bi = u / #{h * s};
        long long p = ((const long long*)data4_#{b * s})[bi * #{s} + t];
        p = p < 0 ? 0 : p >= #{npos} ? #{npos - 1} : p;
        const float* c = data2_#{npos * half} + p * #{half};
        const float* sn = data3_#{npos * half} + p * #{half};
        const float* x = data1_#{n} + u * #{d};
        float* y = data0_#{n} + u * #{d};
        for (int k = 0; k < #{half}; k += 32) {
          vf x1 = LD(x + k), x2 = LD(x + #{half} + k), cc = LD(c + k), ss = LD(sn + k);
          ST(y + k, x1 * cc - x2 * ss);
          ST(y + #{half} + k, x2 * cc + x1 * ss);
        }
      C
      kernel("nx_rope_#{b}x#{h}x#{s}x#{d}", [["float", n], ["float", n], ["float", npos * half], ["float", npos * half],
                                             ["long long", b * s]], b * h * s, unit, threads: threads(b * h * s, n))
    end

    # ***** Softmax over the last axis *****
    def self.softmax(rows, len)
      raise Error, "Softmax over #{len}: not a multiple of 32" unless (len % 32).zero?

      n = rows * len
      nv = len / 32
      # the row in registers when it fits (up to 16 vectors), else a second pass over y
      unit = if nv <= 16
               <<~C.chomp
                 const float* x = data1_#{n} + u * #{len};
                 float* y = data0_#{n} + u * #{len};
                 vf v[#{nv}];
                 for (int k = 0; k < #{nv}; k++) v[k] = LD(x + 32 * k);
                 vf m = v[0];
                 for (int k = 1; k < #{nv}; k++) m = VMAX(m, v[k]);
                 m = vmaxall(m);
                 vf acc = vsplat(0.0f);
                 for (int k = 0; k < #{nv}; k++) { v[k] = (vf)s_of(qexp_s((HVX_Vector)(v[k] - m))); acc += v[k]; }
                 vf inv = (vf)s_of(qrecip_q(q_of((HVX_Vector)vsum(acc))));
                 for (int k = 0; k < #{nv}; k++) ST(y + 32 * k, v[k] * inv);
               C
             else
               <<~C.chomp
                 const float* x = data1_#{n} + u * #{len};
                 float* y = data0_#{n} + u * #{len};
                 vf m = LD(x);
                 for (int k = 32; k < #{len}; k += 32) m = VMAX(m, LD(x + k));
                 m = vmaxall(m);
                 vf acc = vsplat(0.0f);
                 for (int k = 0; k < #{len}; k += 32) { vf e = (vf)s_of(qexp_s((HVX_Vector)(LD(x + k) - m))); ST(y + k, e); acc += e; }
                 vf inv = (vf)s_of(qrecip_q(q_of((HVX_Vector)vsum(acc))));
                 for (int k = 0; k < #{len}; k += 32) ST(y + k, LD(y + k) * inv);
               C
             end
      kernel("nx_softmax_#{rows}x#{len}", [["float", n], ["float", n]], rows, unit, threads: threads(rows, n))
    end

    # ***** attention: Softmax(a @ b * scale + mask) @ v in one kernel, over the key blocks the mask leaves open *****
    # a [g, m, k] (a key / value head's query rows: query heads x positions), b [g, k, n] (its keys, transposed), mask [mr, n]
    # (query row i takes mask row i % mr), v [g, n, d] -> out [g, m, d]. A unit is a tile of 4 query rows. The 32-key blocks
    # where none of the tile's 4 mask rows exceeds -1e6 are skipped: their softmax weights (exp clamped at -87, 1.6e-38 each)
    # are below float resolution beside the row's largest, 1. A row whose every key is masked takes all the blocks, as the
    # unfused kernels do. Scores, softmax and P @ V otherwise follow the matmul, softmax and matmul kernels' arithmetic.
    # (the scores and softmax weights of a thread's tile go to its slice of a scratch region: attention_scratch floats)
    def self.attention_scratch(groups, m, n) = [threads(groups * (m / 4), THREAD_MIN), 1].max * 4 * n

    def self.attention(groups, m, mr, k, n, d, scale, aligned: {})
      raise Error, "attention: keys #{n} (% 32), values #{d} (% 32), query rows #{m} (% 4)" unless (n % 32).zero? && (d % 32).zero? && (m % 4).zero?

      nb = n / 32
      cv = [4, 2, 1].find { |x| ((d / 32) % x).zero? } # value vectors a P @ V tile
      tiles = m / 4
      na, nk, nmask, nv, no = groups * m * k, groups * k * n, mr * n, groups * n * d, groups * m * d
      sc = format("%.9gf", scale)
      # a vector load or store: aligned when the operand's region offset and every row stride keep 128 bytes
      ld = ->(op, ptr) { aligned[op] ? "(*(const HVX_Vector*)(#{ptr}))" : "((HVX_Vector)LD(#{ptr}))" }
      st = ->(ptr, v) { aligned[:out] ? "*(HVX_Vector*)(#{ptr}) = #{v};" : "ST(#{ptr}, (vf)#{v});" }
      zero = ->(names) { names.map { |x| "#{x} = Q6_V_vzero()" }.join(", ") }
      # the scores of key blocks b0 .. b0 + bs - 1 for the tile's 4 rows: a @ b * scale + mask, as the matmul's epilogue
      scores = lambda do |bs|
        cs = (0...4).flat_map { |r| (0...bs).map { |j| "c#{r}_#{j}" } }
        fma = (0...4).map { |r| "{ HVX_Vector a = qsplat(A[#{r * k} + kk]); #{(0...bs).map { |j| "QFMA(c#{r}_#{j}, a, b#{j});" }.join(" ")} }" }
        stores = (0...4).flat_map do |r|
          (0...bs).map do |j|
            "*(HVX_Vector*)(S + #{r * n} + (b0 + #{j}) * 32) = s_of(Q6_Vqf32_vadd_Vqf32Vsf(Q6_Vqf32_vmpy_VsfVsf(s_of(c#{r}_#{j}), " \
              "qsplat(#{sc})), #{ld.(:mask, "M#{r} + (b0 + #{j}) * 32")}));"
          end
        end
        <<~C.chomp
          HVX_Vector #{zero.(cs)};
          for (int kk = 0; kk < #{k}; kk++) {
            const float* br = B + kk * #{n} + b0 * 32;
            HVX_Vector #{(0...bs).map { |j| "b#{j} = #{ld.(:b, "br + #{32 * j}")}" }.join(", ")};
            #{fma.join("\n  ")}
          }
          #{stores.join("\n")}
        C
      end
      ps = (0...4).flat_map { |r| (0...cv).map { |q| "p#{r}_#{q}" } }
      pv = (0...4).map { |r| "{ HVX_Vector a = qsplat(S[#{r * n} + j]); #{(0...cv).map { |q| "QFMA(p#{r}_#{q}, a, v#{q});" }.join(" ")} }" }
      pst = (0...4).flat_map { |r| (0...cv).map { |q| st.("O + #{r * d} + dc + #{32 * q}", "QF(p#{r}_#{q})") } }
      ind = ->(text, sp) { text.gsub(/^/, " " * sp).lstrip }
      # the pool's threads take tiles in turn (tile t on thread t % nt), so they sweep one head's keys and values together
      # instead of four heads' at once (1 MB, past the L2)
      nt = threads(groups * tiles, THREAD_MIN)
      stride = [nt, 1].max
      unit = <<~C.chomp
        for (int t = u; t < #{groups * tiles}; t += #{stride}) {
        const int g = t / #{tiles}, i0 = (t % #{tiles}) * 4;
        const float* A = data1_#{na} + g * #{m * k} + i0 * #{k};
        const float* B = data2_#{nk} + g * #{k * n};
        const float* V = data4_#{nv} + g * #{n * d};
        float* O = data0_#{no} + g * #{m * d} + i0 * #{d};
        const float* M0 = data3_#{nmask} + ((i0 + 0) % #{mr}) * #{n};
        const float* M1 = data3_#{nmask} + ((i0 + 1) % #{mr}) * #{n};
        const float* M2 = data3_#{nmask} + ((i0 + 2) % #{mr}) * #{n};
        const float* M3 = data3_#{nmask} + ((i0 + 3) % #{mr}) * #{n};
        /* the blocks any of the 4 rows leaves open, and whether a row has none (lanes folded once a block and once a row) */
        int lo = #{nb}, hi = 0, full = 0;
        vf rm0 = vsplat(-3e38f), rm1 = rm0, rm2 = rm0, rm3 = rm0;
        for (int b = 0; b < #{nb}; b++) {
          vf x0 = (vf)#{ld.(:mask, "M0 + 32 * b")}, x1 = (vf)#{ld.(:mask, "M1 + 32 * b")};
          vf x2 = (vf)#{ld.(:mask, "M2 + 32 * b")}, x3 = (vf)#{ld.(:mask, "M3 + 32 * b")};
          rm0 = VMAX(rm0, x0), rm1 = VMAX(rm1, x1), rm2 = VMAX(rm2, x2), rm3 = VMAX(rm3, x3);
          if (vmaxall(VMAX(VMAX(x0, x1), VMAX(x2, x3)))[0] > -1e6f) { if (b < lo) lo = b; hi = b + 1; }
        }
        full = vmaxall(rm0)[0] <= -1e6f || vmaxall(rm1)[0] <= -1e6f || vmaxall(rm2)[0] <= -1e6f || vmaxall(rm3)[0] <= -1e6f;
        if (full) lo = 0, hi = #{nb};
        float* S = data5_#{stride * 4 * n} + u * #{4 * n};
        /* DDR -> L2: the keys of the open blocks (one l2fetch box: k rows of their width), later the values */
        { unsigned long long bx = ((unsigned long long)#{n * 4} << 32) | ((unsigned long long)((hi - lo) * 128) << 16) | #{k};
          __asm__ volatile("l2fetch(%0, %1)" ::"r"(B + lo * 32), "r"(bx)); }
        int b0 = lo;
        for (; b0 + 4 <= hi; b0 += 4) {
          #{ind.(scores.(4), 2)}
        }
        for (; b0 < hi; b0++) {
          #{ind.(scores.(1), 2)}
        }
        { unsigned long long bx = ((unsigned long long)#{d * 4} << 32) | ((unsigned long long)#{d * 4} << 16) | (unsigned)((hi - lo) * 32);
          __asm__ volatile("l2fetch(%0, %1)" ::"r"(V + lo * #{32 * d}), "r"(bx)); }
        for (int r = 0; r < 4; r++) {
          float* s = S + r * #{n};
          vf mx = *(const vf*)(s + lo * 32);
          for (int b = lo + 1; b < hi; b++) mx = VMAX(mx, *(const vf*)(s + 32 * b));
          mx = vmaxall(mx);
          vf acc = vsplat(0.0f);
          for (int b = lo; b < hi; b++) { vf e = (vf)s_of(qexp_s((HVX_Vector)(*(const vf*)(s + 32 * b) - mx))); *(vf*)(s + 32 * b) = e; acc += e; }
          vf inv = (vf)s_of(qrecip_q(q_of((HVX_Vector)vsum(acc))));
          for (int b = lo; b < hi; b++) *(vf*)(s + 32 * b) = *(const vf*)(s + 32 * b) * inv;
        }
        for (int dc = 0; dc < #{d}; dc += #{32 * cv}) {
          HVX_Vector #{zero.(ps)};
          for (int j = lo * 32; j < hi * 32; j++) {
            const float* vr = V + j * #{d} + dc;
            HVX_Vector #{(0...cv).map { |q| "v#{q} = #{ld.(:v, "vr + #{32 * q}")}" }.join(", ")};
            #{pv.join("\n    ")}
          }
          #{pst.join("\n  ")}
        }
        }
      C
      # a unit per thread (its tiles in the loop above); a tile is a k loop per key block: always worth a thread
      kernel("nx_attention_#{groups}x#{m}x#{n}x#{d}", [["float", no], ["float", na], ["float", nk], ["float", nmask], ["float", nv],
                                                      ["float", stride * 4 * n]], stride, unit, threads: nt)
    end

    # ***** MatMul: a [..., M, K] @ b [..., K, N], batch axes broadcast, with an optional epilogue expression over the
    # accumulator ([:acc]) and more inputs (shapes broadcast to the output) *****
    # Trailing batch axes along which b is broadcast fold into M (the rows of a group of query heads that share a key head).
    # N % 32 == 0: register tiles of R rows x C vectors, each b vector loaded once per k for the R rows; a unit is one tile.
    # aligned: which operands start on 128 bytes (:b, :out, epilogue operand j); their vector accesses are then aligned when
    # every row and batch step is a multiple of 32 floats
    def self.matmul(as, bs, epi: nil, epi_ins: [], aligned: {})
      a = as.size == 1 ? [1] + as : as
      b = bs.size == 1 ? bs + [1] : bs
      m, k = a[-2], a[-1]
      k2, nn = b[-2], b[-1]
      raise Error, "MatMul #{as.inspect} @ #{bs.inspect}: K differs" unless k == k2

      batch = broadcast(a[0..-3], b[0..-3])
      out = batch + [m, nn]
      ab = [1] * (batch.size - (a.size - 2)) + a[0..-3]
      bb = [1] * (batch.size - (b.size - 2)) + b[0..-3]
      # fold trailing batch axes where a is whole and b broadcast into the rows
      fm, fb = m, batch.dup
      while !fb.empty? && bb[fb.size - 1] == 1 && ab[fb.size - 1] == fb.last && fb.last > 1
        fm *= fb.pop
      end
      nfb = fb.size
      sa = bstrides(ab[0...nfb], fb).map { |x| x * fm * k }
      sb = bstrides(bb[0...nfb], fb).map { |x| x * k * nn }
      so = strides(fb).map { |x| x * fm * nn }
      na, nb, no = as.reduce(1, :*), bs.reduce(1, :*), out.reduce(1, :*)
      raise Error, "MatMul N #{nn}: not a multiple of 32" unless (nn % 32).zero?

      nv = nn / 32
      cv = [nv, 4].min
      cv -= 1 until (nv % cv).zero?
      r = [fm, 4].min
      r -= 1 until (fm % r).zero?
      nbatch = fb.reduce(1, :*)
      tiles_m, tiles_n = fm / r, nv / cv
      units = nbatch * tiles_m * tiles_n
      # epilogue operands: strides over the output (out dims), then the offset of row i, column j
      est = epi_ins.map { |s| bstrides(s, out) }
      raise Error, "MatMul epilogue: an operand moves along N by #{est.map(&:last)}" unless est.all? { |s| [0, 1].include?(s.last) }

      ostrides = strides(out)
      # the epilogue operand's offset at (batch-and-row flat index R, column j): R spans out[0..-2] in row-major order
      rows_dims = out[0..-2]
      unit = +<<~C
        const int bt = u / #{tiles_m * tiles_n}, rt = (u / #{tiles_n}) % #{tiles_m}, ct = u % #{tiles_n};
        const float* A = data1_#{na} + #{offset_c("bt", fb, sa)} + rt * #{r * k};
        const float* B = data2_#{nb} + #{offset_c("bt", fb, sb)} + ct * #{cv * 32};
        float* C = data0_#{no} + #{offset_c("bt", fb, so)} + rt * #{r * nn} + ct * #{cv * 32};
        const int row0 = bt * #{fm} + rt * #{r};
      C
      acc = (0...r).flat_map { |i| (0...cv).map { |c| "c#{i}_#{c}" } }
      cst = aligned[:out] ? "STA" : "ST"
      unit << "HVX_Vector #{acc.map { |x| "#{x} = Q6_V_vzero()" }.join(", ")};\n"
      unit << "for (int kk = 0; kk < #{k}; kk++) {\n"
      unit << "  const float* br = B + kk * #{nn};\n"
      bty = aligned[:b] && sb.all? { |x| (x % 32).zero? } ? "HVX_Vector" : "HVX_UVector"
      unit << "  HVX_Vector #{(0...cv).map { |c| "b#{c} = *(const #{bty}*)(br + #{c * 32})" }.join(", ")};\n"
      (0...r).each do |i|
        unit << "  { HVX_Vector a = qsplat(A[#{i * k} + kk]); #{(0...cv).map { |c| "QFMA(c#{i}_#{c}, a, b#{c});" }.join(" ")} }\n"
      end
      unit << "}\n"
      (0...r).each do |i|
        (0...cv).each do |c|
          col = "ct * #{cv * 32} + #{c * 32}"
          if epi
            loads = { acc: "c#{i}_#{c}" }
            epi_ins.each_index do |j|
              off = "#{offset_c("(row0 + #{i})", rows_dims, est[j][0..-2])} + #{est[j].last.zero? ? "0" : col}"
              ea = aligned[j] && est[j].all? { |x| (x % 32).zero? || x == 1 } && (nn % 32).zero? && est[j][-2].to_i % 32 == 0
              loads[j] = if est[j].last.zero? then "vsplat(data#{j + 3}_#{epi_ins[j].reduce(1, :*)}[#{off}])"
                         elsif ea then "(*(const vf*)(data#{j + 3}_#{epi_ins[j].reduce(1, :*)} + #{off}))"
                         else "LD(data#{j + 3}_#{epi_ins[j].reduce(1, :*)} + #{off})"
                         end
            end
            unit << "#{cst}(C + #{i * nn + c * 32}, #{vf_expr(epi, loads)});\n"
          else
            unit << "#{cst}(C + #{i * nn + c * 32}, QF(c#{i}_#{c}));\n"
          end
        end
      end
      _ = ostrides
      params = [["float", no], ["float", na], ["float", nb], *epi_ins.map { |s| ["float", s.reduce(1, :*)] }]
      [*kernel("nx_matmul_#{out.join("x")}_k#{k}", params, units, unit.chomp, threads: threads(units, no * k / 8)), out]
    end

    # ***** copies: y[out index] = x[in offset + sum(index_i * in_stride_i)] (Transpose, Split, Slice) *****
    def self.copy(out, in_strides, in_off, in_n, base = "nx_copy")
      n = out.reduce(1, :*)
      inner = out.last
      outer = out[0..-2]
      units = outer.reduce(1, :*)
      vec = (inner % 32).zero? && in_strides.last == 1
      unit = "const float* x = data1_#{in_n} + #{in_off} + #{offset_c("u", outer, in_strides[0..-2])};\n" \
             "float* y = data0_#{n} + u * #{inner};\n"
      unit += if vec then "for (int k = 0; k < #{inner}; k += 32) ST(y + k, LD(x + k));"
              else "for (int k = 0; k < #{inner}; k++) y[k] = x[k * #{in_strides.last}];"
              end
      kernel("#{base}_#{out.join("x")}", [["float", n], ["float", in_n]], units, unit, threads: threads(units, n))
    end

    # ***** ArgMax over the last axis (the first index of the largest), as int64 *****
    def self.argmax(rows, len)
      raise Error, "ArgMax over #{len}: not a multiple of 32" unless (len % 32).zero?

      unit = <<~C.chomp
        const float* x = data1_#{rows * len} + u * #{len};
        vf m = LD(x);
        for (int k = 32; k < #{len}; k += 32) m = VMAX(m, LD(x + k));
        const float mx = vmaxall(m)[0];
        int at = 0;
        for (int k = 0; k < #{len}; k += 32) {
          vf v = LD(x + k);
          int l = 0;
          for (; l < 32; l++) if (v[l] == mx) break;
          if (l < 32) { at = k + l; break; }
        }
        data0_#{rows}[u] = at;
      C
      kernel("nx_argmax_#{rows}x#{len}", [["long long", rows], ["float", rows * len]], rows, unit, threads: threads(rows, rows * len))
    end

    # ***** a reduction over the last axis (max, sum, mean), one row per unit *****
    def self.reduce_last(rows, len, op)
      n = rows * len
      unit = if (len % 32).zero?
               init = op == :max ? "LD(x)" : "vsplat(0.0f)"
               step = op == :max ? "a = VMAX(a, LD(x + k));" : "a += LD(x + k);"
               fin = op == :max ? "vmaxall(a)[0]" : "vsum(a)[0]#{op == :mean ? " * #{fmt(1.0 / len)}" : ""}"
               "const float* x = data1_#{n} + u * #{len};\nvf a = #{init};\nfor (int k = #{op == :max ? 32 : 0}; k < #{len}; k += 32) #{step}\n" \
                 "data0_#{rows}[u] = #{fin};"
             else
               acc = op == :max ? "x[k] > a ? x[k] : a" : "a + x[k]"
               "const float* x = data1_#{n} + u * #{len};\nfloat a = #{op == :max ? "x[0]" : "0.0f"};\n" \
                 "for (int k = #{op == :max ? 1 : 0}; k < #{len}; k++) a = #{acc};\ndata0_#{rows}[u] = a#{op == :mean ? " * #{fmt(1.0 / len)}" : ""};"
             end
      kernel("nx_reduce_#{op}_#{rows}x#{len}", [["float", rows], ["float", n]], rows, unit, threads: threads(rows, n))
    end

    # ***** rows of an int8 table with a scale per row, gathered by int64 indices (clamped to the table) and dequantized *****
    def self.gather_rows_i8(nidx, nrow, rowlen)
      unit = <<~C.chomp
        long long r = data3_#{nidx}[u];
        r = r < 0 ? r + #{nrow} : r;
        r = r < 0 ? 0 : r >= #{nrow} ? #{nrow - 1} : r;
        const signed char* q = data1_#{nrow * rowlen} + r * #{rowlen};
        const float s = data2_#{nrow}[r];
        float* y = data0_#{nidx * rowlen} + u * #{rowlen};
        for (int k = 0; k < #{rowlen}; k++) y[k] = (float)q[k] * s;
      C
      kernel("nx_gather_i8_#{nidx}x#{rowlen}", [["float", nidx * rowlen], ["signed char", nrow * rowlen], ["float", nrow],
                                                 ["long long", nidx]], nidx, unit)
    end

    # ***** Cast float -> int64 (toward zero) *****
    # v68's qf32 add / subtract and the conversion back to IEEE are not exact: x + 0 comes back a unit in the last place off
    # (-1 -> -0.9999999, 1 -> 1.0000001), and truncation would then turn -1 (a padding row's position) into 0 and a token id
    # 59581 into 59580. So a value within 8 units in the last place of an integer is that integer; others truncate.
    def self.cast_f32_i64(n)
      kernel("nx_cast_i64_#{n}", [["long long", n], ["float", n]], n, <<~C.chomp)
        const float x = data1_#{n}[u], r = __builtin_rintf(x);
        data0_#{n}[u] = (long long)(__builtin_fabsf(x - r) <= 8.0f * 1.1920929e-7f * __builtin_fabsf(r) + 1e-30f ? r : x);
      C
    end

    # ***** Cast int64 -> float *****
    # ScatterElements (reduction none) into data already in the output: out[.., idx[u], ..] = upd[u] along axis, one update
    # element a unit (a negative index counts from the end)
    def self.scatter_elements(data, upd, axis)
      n, m = data.reduce(1, :*), upd.reduce(1, :*)
      ds, us = strides(data), strides(upd)
      off = upd.each_index.reject { |d| d == axis }.map { |d| "(u / #{us[d]} % #{upd[d]}) * #{ds[d]}" }
      unit = "long long i = data1_#{m}[u];\nif (i < 0) i += #{data[axis]};\n" \
             "data0_#{n}[#{(off + ["(int)i * #{ds[axis]}"]).join(" + ")}] = data2_#{m}[u];"
      kernel("nx_scatter_#{upd.join("x")}", [["float", n], ["long long", m], ["float", m]], m, unit, threads: threads(m, m * 4))
    end

    # Expand: x (dims ins, numpy-broadcast) to out, one element a unit; ty the C element type (float or long long)
    def self.expand(ins, out, ty)
      n, m = out.reduce(1, :*), ins.reduce(1, :*)
      unit = "data0_#{n}[u] = data1_#{m}[#{offset_c("u", out, bstrides(ins, out))}];"
      kernel("nx_expand_#{ty == "float" ? "" : "i64_"}#{out.join("x")}", [[ty, n], [ty, m]], n, unit, threads: threads(n, n))
    end

    def self.cast_i64_f32(n)
      kernel("nx_cast_#{n}", [["float", n], ["long long", n]], n, "data0_#{n}[u] = (float)data1_#{n}[u];")
    end
  end
end
