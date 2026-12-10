# frozen_string_literal: true
# The HVX kernels onnx_dsp.rb gives the ops of a decoder layer besides the int4 GEMM (docs/notes/uop-onnx-dsp.md): elementwise
# arithmetic with broadcasting, RMSNormalization, RotaryEmbedding, Softmax, batched MatMul, Transpose / Split copies, ArgMax and
# Cast. Each generator takes the shapes (and constants) and returns [name, C source]; the kernel's parameters are its buffers,
# output first, as `float* restrict data<j>_<elements>` (the form dsp_graph.rb scans).
#
# Values are float32. The code is C over clang's ext_vector_type(32) floats (one 128-byte HVX vector), which hexagon-clang
# lowers to HVX (v68: qf32 arithmetic); loads and stores go through an unaligned vector type, since views (a Split's slices, a
# row of a reshaped value) need not start on 128 bytes. HVX has no float division, square root or exp, so:
#   - exp: 2^n * p(r), n = round(x / ln 2) by the 1.5 * 2^23 rounding trick (its bits give n as an integer), r = x - n ln 2 in
#     two parts, p a degree-7 Taylor polynomial (relative error < 2e-7 on |r| <= ln 2 / 2); x clamped to [-87, 88];
#   - 1 / d: the 0x7EF311C7 bit estimate and three Newton steps (< 1e-7 relative error for normal d);
#   - 1 / sqrt(s) (a scalar, once a row): the 0x5F3759DF estimate and four Newton steps.
require "digest"

module UopGen
  module OnnxDSPOps
    class Error < StandardError; end

    PRELUDE = <<~C
      typedef float vf __attribute__((ext_vector_type(32)));
      typedef int vi __attribute__((ext_vector_type(32)));
      typedef float vfu __attribute__((ext_vector_type(32), aligned(4)));
      #define LD(p) (*(const vfu*)(p))
      #define ST(p, v) (*(vfu*)(p) = (v))
      static inline vf vsplat(float x) { return (vf)x; }
      static inline vf vexp(vf x) {
        x = __builtin_elementwise_min(__builtin_elementwise_max(x, vsplat(-87.0f)), vsplat(88.0f));
        const vf magic = vsplat(12582912.0f);
        vf t = x * vsplat(1.44269504088896341f) + magic;
        vi n = (vi)t - (vi)magic;
        vf nf = t - magic;
        vf r = x - nf * vsplat(0.693145751953125f) - nf * vsplat(1.42860682030941723212e-6f);
        vf p = vsplat(1.0f / 5040.0f);
        p = p * r + vsplat(1.0f / 720.0f);
        p = p * r + vsplat(1.0f / 120.0f);
        p = p * r + vsplat(1.0f / 24.0f);
        p = p * r + vsplat(1.0f / 6.0f);
        p = p * r + vsplat(0.5f);
        p = p * r + vsplat(1.0f);
        p = p * r + vsplat(1.0f);
        return p * (vf)((n + 127) << 23);
      }
      static inline vf vrecip(vf d) {
        vf y = (vf)((vi)0x7EF311C7 - (vi)d);
        y = y * (vsplat(2.0f) - d * y);
        y = y * (vsplat(2.0f) - d * y);
        y = y * (vsplat(2.0f) - d * y);
        return y;
      }
      static inline float hsum(vf v) {
        float s = 0.0f;
        for (int i = 0; i < 32; i++) s += v[i];
        return s;
      }
      static inline float hmax(vf v) {
        float s = v[0];
        for (int i = 1; i < 32; i++) s = v[i] > s ? v[i] : s;
        return s;
      }
      static inline float rsqrt1(float s) {
        union { float f; unsigned u; } c = {s};
        c.u = 0x5F3759DFu - (c.u >> 1);
        float y = c.f;
        for (int i = 0; i < 4; i++) y = y * (1.5f - 0.5f * s * y * y);
        return y;
      }
      static inline float srecip(float d) {
        union { float f; unsigned u; } c = {d};
        c.u = 0x7EF311C7u - c.u;
        float y = c.f;
        for (int i = 0; i < 4; i++) y = y * (2.0f - d * y);
        return y;
      }
    C

    def self.fmt(x)
      s = format("%.9g", x.to_f)
      s = "#{s}.0" unless s.match?(/[.eE]|inf|nan/)
      s.match?(/inf|nan/) ? (x.positive? ? "__builtin_inff()" : "-__builtin_inff()") : "#{s}f"
    end

    # a kernel's source: the prelude, `noinline` signature over its buffers (out first), the body; the name gets the hash of
    # the source so two kernels of one shape but other constants differ
    def self.kernel(base, params, body)
      sig = params.each_with_index.map do |(ty, n), j|
        "#{ty}* restrict __attribute__((align_value(4))) data#{j}_#{n}"
      end.join(", ")
      core = "#{PRELUDE}\n__attribute__((noinline)) void KNAME(#{sig}) {\n#{body}}\n"
      name = "#{base}_#{Digest::SHA256.hexdigest(core)[0, 8]}"
      [name, core.sub("KNAME", name)]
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

    # ***** elementwise *****
    # expr: a tree [:in, j] | [:const, x] | [op, a, b] / [op, a] over op in :add :sub :mul :div :neg :sigmoid :max :min;
    # inputs: shapes of the buffer inputs (data1.. in order); out: output shape
    def self.c_expr(e, vec, loads)
      case e[0]
      when :in then loads[e[1]]
      when :const then vec ? "vsplat(#{fmt(e[1])})" : fmt(e[1])
      when :add then "(#{c_expr(e[1], vec, loads)} + #{c_expr(e[2], vec, loads)})"
      when :sub then "(#{c_expr(e[1], vec, loads)} - #{c_expr(e[2], vec, loads)})"
      when :mul then "(#{c_expr(e[1], vec, loads)} * #{c_expr(e[2], vec, loads)})"
      when :div
        vec ? "(#{c_expr(e[1], vec, loads)} * vrecip(#{c_expr(e[2], vec, loads)}))" : "(#{c_expr(e[1], vec, loads)} / #{c_expr(e[2], vec, loads)})"
      when :neg then "(-#{c_expr(e[1], vec, loads)})"
      when :sigmoid
        a = c_expr(e[1], vec, loads)
        vec ? "vrecip(vsplat(1.0f) + vexp(-#{a}))" : "srecip(1.0f + vexp(vsplat(-#{a}))[0])"
      else raise Error, "elementwise op #{e[0]}"
      end
    end

    def self.elementwise(ins, out, expr)
      n = out.reduce(1, :*)
      st = ins.map { |s| bstrides(s, out) }
      inner = out.last || 1
      vec = (inner % 32).zero? && st.all? { |s| [0, 1].include?(s.last || 0) }
      outer = out[0..-2] || []
      ost = strides(out)
      loops = outer.each_index.map { |i| "for (int i#{i} = 0; i#{i} < #{outer[i]}; i#{i}++) " }.join
      off = lambda do |s|
        terms = outer.each_index.filter_map { |i| s[i].zero? ? nil : "i#{i} * #{s[i]}" }
        terms.empty? ? "0" : terms.join(" + ")
      end
      decl = ins.each_index.map { |j| "  const float* in#{j} = data#{j + 1}_#{ins[j].reduce(1, :*)};\n" }.join
      body = +decl
      if vec
        loads = ins.each_index.map { |j| st[j].last.to_i.zero? ? "vsplat(in#{j}[b#{j}])" : "LD(in#{j} + b#{j} + k)" }
        body << "  #{loops}{\n"
        ins.each_index { |j| body << "    const int b#{j} = #{off.call(st[j])};\n" }
        body << "    float* o = data0_#{n} + #{off.call(ost)};\n"
        body << "    for (int k = 0; k < #{inner}; k += 32) ST(o + k, #{c_expr(expr, true, loads)});\n  }\n"
      else
        idx = ->(s) { (outer.each_index.filter_map { |i| s[i].zero? ? nil : "i#{i} * #{s[i]}" } + (s.last.to_i.zero? ? [] : ["k * #{s.last}"])).then { |t| t.empty? ? "0" : t.join(" + ") } }
        loads = ins.each_index.map { |j| "in#{j}[#{idx.call(st[j])}]" }
        body << "  #{loops}for (int k = 0; k < #{inner}; k++) data0_#{n}[#{idx.call(ost)}] = #{c_expr(expr, false, loads)};\n"
      end
      kernel("nx_ew_#{out.join("x")}", [["float", n], *ins.map { |s| ["float", s.reduce(1, :*)] }], body)
    end

    # ***** RMSNormalization over the last axis: y = x / sqrt(mean(x^2) + eps) * scale *****
    def self.rms_norm(rows, len, eps)
      raise Error, "RMSNormalization over #{len}: not a multiple of 32" unless (len % 32).zero?

      n = rows * len
      body = <<~C
        for (int r = 0; r < #{rows}; r++) {
          const float* x = data1_#{n} + r * #{len};
          float* y = data0_#{n} + r * #{len};
          vf acc = vsplat(0.0f);
          for (int k = 0; k < #{len}; k += 32) { vf v = LD(x + k); acc += v * v; }
          vf s = vsplat(rsqrt1(hsum(acc) * #{fmt(1.0 / len)} + #{fmt(eps)}));
          for (int k = 0; k < #{len}; k += 32) ST(y + k, LD(x + k) * s * LD(data2_#{len} + k));
        }
      C
      kernel("nx_rms_#{rows}x#{len}", [["float", n], ["float", n], ["float", len]], body)
    end

    # ***** RotaryEmbedding (opset 23, interleaved 0, the whole head rotated): x [B, H, S, D], cos / sin [P, D / 2],
    # position_ids [B, S] int64 *****
    def self.rotary(b, h, s, d, npos)
      half = d / 2
      raise Error, "RotaryEmbedding head size #{d}: half not a multiple of 32" unless (half % 32).zero?

      n = b * h * s * d
      body = <<~C
        for (int bi = 0; bi < #{b}; bi++)
          for (int t = 0; t < #{s}; t++) {
            long long p = ((const long long*)data4_#{b * s})[bi * #{s} + t];
            if (p < 0) p = 0;
            if (p >= #{npos}) p = #{npos - 1};
            const float* c = data2_#{npos * half} + p * #{half};
            const float* sn = data3_#{npos * half} + p * #{half};
            for (int hi = 0; hi < #{h}; hi++) {
              const int o = ((bi * #{h} + hi) * #{s} + t) * #{d};
              const float* x = data1_#{n} + o;
              float* y = data0_#{n} + o;
              for (int k = 0; k < #{half}; k += 32) {
                vf x1 = LD(x + k), x2 = LD(x + #{half} + k), cc = LD(c + k), ss = LD(sn + k);
                ST(y + k, x1 * cc - x2 * ss);
                ST(y + #{half} + k, x2 * cc + x1 * ss);
              }
            }
          }
      C
      kernel("nx_rope_#{b}x#{h}x#{s}x#{d}", [["float", n], ["float", n], ["float", npos * half], ["float", npos * half], ["long long", b * s]], body)
    end

    # ***** Softmax over the last axis *****
    def self.softmax(rows, len)
      raise Error, "Softmax over #{len}: not a multiple of 32" unless (len % 32).zero?

      n = rows * len
      nv = len / 32
      body = <<~C
        for (int r = 0; r < #{rows}; r++) {
          const float* x = data1_#{n} + r * #{len};
          float* y = data0_#{n} + r * #{len};
          vf m = LD(x);
          for (int k = 32; k < #{len}; k += 32) m = __builtin_elementwise_max(m, LD(x + k));
          vf mx = vsplat(hmax(m));
          vf acc = vsplat(0.0f);
          for (int k = 0; k < #{len}; k += 32) { vf e = vexp(LD(x + k) - mx); ST(y + k, e); acc += e; }
          vf inv = vsplat(srecip(hsum(acc)));
          for (int k = 0; k < #{len}; k += 32) ST(y + k, LD(y + k) * inv);
        }
      C
      _ = nv
      kernel("nx_softmax_#{rows}x#{len}", [["float", n], ["float", n]], body)
    end

    # ***** MatMul: a [..., M, K] @ b [..., K, N], batch axes broadcast; N % 32 == 0 vectorizes along N *****
    def self.matmul(as, bs)
      a = as.size == 1 ? [1] + as : as
      b = bs.size == 1 ? bs + [1] : bs
      m, k = a[-2], a[-1]
      k2, nn = b[-2], b[-1]
      raise Error, "MatMul #{as.inspect} @ #{bs.inspect}: K differs" unless k == k2

      batch = broadcast(a[0..-3], b[0..-3])
      out = batch + [m, nn]
      sa = bstrides(a[0..-3], batch).map { |x| x * m * k }
      sb = bstrides(b[0..-3], batch).map { |x| x * k * nn }
      so = strides(batch).map { |x| x * m * nn }
      loops = batch.each_index.map { |i| "for (int i#{i} = 0; i#{i} < #{batch[i]}; i#{i}++) " }.join
      off = ->(s) { (batch.each_index.filter_map { |i| s[i].zero? ? nil : "i#{i} * #{s[i]}" }).then { |t| t.empty? ? "0" : t.join(" + ") } }
      na, nb, no = as.reduce(1, :*), bs.reduce(1, :*), out.reduce(1, :*)
      body = +"  #{loops}{\n    const float* A = data1_#{na} + #{off.call(sa)};\n    const float* B = data2_#{nb} + #{off.call(sb)};\n" \
              "    float* C = data0_#{no} + #{off.call(so)};\n"
      if (nn % 32).zero?
        nv = nn / 32
        blk = [nv, 8].min
        blk -= 1 until (nv % blk).zero?
        body << <<~C.gsub(/^/, "    ")
          for (int i = 0; i < #{m}; i++)
            for (int j = 0; j < #{nn}; j += #{blk * 32}) {
              #{(0...blk).map { |t| "vf c#{t} = vsplat(0.0f);" }.join(" ")}
              for (int kk = 0; kk < #{k}; kk++) {
                vf a = vsplat(A[i * #{k} + kk]);
                const float* br = B + kk * #{nn} + j;
                #{(0...blk).map { |t| "c#{t} += a * LD(br + #{t * 32});" }.join(" ")}
              }
              #{(0...blk).map { |t| "ST(C + i * #{nn} + j + #{t * 32}, c#{t});" }.join(" ")}
            }
        C
      else
        body << <<~C.gsub(/^/, "    ")
          for (int i = 0; i < #{m}; i++)
            for (int j = 0; j < #{nn}; j++) {
              float s = 0.0f;
              for (int kk = 0; kk < #{k}; kk++) s += A[i * #{k} + kk] * B[kk * #{nn} + j];
              C[i * #{nn} + j] = s;
            }
        C
      end
      body << "  }\n"
      [*kernel("nx_matmul_#{out.join("x")}_k#{k}", [["float", no], ["float", na], ["float", nb]], body), out]
    end

    # ***** copies: y[out index] = x[in offset + sum(index_i * in_stride_i)] (Transpose, Split, Slice) *****
    # in_strides: per output axis, in elements; in_off: the source offset in elements; in_n: the source's elements
    def self.copy(out, in_strides, in_off, in_n, base = "nx_copy")
      n = out.reduce(1, :*)
      inner = out.last
      vec = (inner % 32).zero? && in_strides.last == 1
      outer = out[0..-2]
      loops = outer.each_index.map { |i| "for (int i#{i} = 0; i#{i} < #{outer[i]}; i#{i}++) " }.join
      ost = strides(out)
      oo = (outer.each_index.map { |i| "i#{i} * #{ost[i]}" }).then { |t| t.empty? ? "0" : t.join(" + ") }
      io = ([in_off.to_s] + outer.each_index.filter_map { |i| in_strides[i].zero? ? nil : "i#{i} * #{in_strides[i]}" }).join(" + ")
      body = if vec
               "  #{loops}{\n    const float* x = data1_#{in_n} + #{io};\n    float* y = data0_#{n} + #{oo};\n" \
                 "    for (int k = 0; k < #{inner}; k += 32) ST(y + k, LD(x + k));\n  }\n"
             else
               "  #{loops}{\n    const float* x = data1_#{in_n} + #{io};\n    float* y = data0_#{n} + #{oo};\n" \
                 "    for (int k = 0; k < #{inner}; k++) y[k] = x[k * #{in_strides.last}];\n  }\n"
             end
      kernel("#{base}_#{out.join("x")}", [["float", n], ["float", in_n]], body)
    end

    # ***** ArgMax over the last axis (the first index of the largest), the index written as float (an ArgMax + Cast to float)
    # or int64 *****
    def self.argmax(rows, len, as_float)
      raise Error, "ArgMax over #{len}: not a multiple of 32" unless (len % 32).zero?

      ot = as_float ? "float" : "long long"
      body = <<~C
        for (int r = 0; r < #{rows}; r++) {
          const float* x = data1_#{rows * len} + r * #{len};
          vf m = LD(x);
          for (int k = 32; k < #{len}; k += 32) m = __builtin_elementwise_max(m, LD(x + k));
          float mx = hmax(m);
          int at = 0;
          for (int k = 0; k < #{len}; k += 32) {
            vf v = LD(x + k);
            int hit = 0;
            for (int l = 0; l < 32; l++) hit |= v[l] == mx;
            if (hit) { for (int l = 0; l < 32; l++) if (v[l] == mx) { at = k + l; break; } break; }
          }
          data0_#{rows}[r] = (#{ot})at;
        }
      C
      kernel("nx_argmax_#{rows}x#{len}", [[ot, rows], ["float", rows * len]], body)
    end

    # ***** Cast int64 -> float *****
    def self.cast_i64_f32(n)
      kernel("nx_cast_#{n}", [["float", n], ["long long", n]], "  for (int i = 0; i < #{n}; i++) data0_#{n}[i] = (float)data1_#{n}[i];\n")
    end
  end
end
