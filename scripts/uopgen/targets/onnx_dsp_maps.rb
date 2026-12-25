# frozen_string_literal: true
# Kernels over whole feature maps for onnx_dsp.rb, in the layouts of onnx_dsp_conv.rb (px16) and onnx_dsp_conv8.rb (q8):
#   - elementwise: any expression (onnx_dsp_ops.rb's trees) over maps, values of one pixel an image and constants of a channel, read and
#     written in fp16 or 8 bits; of one 8-bit map to 8 bits: a table of 256 results;
#   - a selection of channels from several maps (Concat, Slice, Split and a channel shuffle are that, and so is any chain of them);
#   - LayerNormalization over the channels.
module UopGen
  module OnnxDSPMaps
    CV = OnnxDSPConv
    C8 = OnnxDSPConv8
    OPS = OnnxDSPOps

    # an operand: kind :map (a region of the same pixels), :pixel (one pixel an image), :channel (a float32 for each channel), or :select
    # (from: [[operand's part, channel]] for each channel; one region a part). q: [scale, zero point] of 8 bits, else fp16; tables: which parts of
    # a selection that is only copied have another scale than the result: a last region holds a table for each part
    Leaf = Struct.new(:kind, :geom, :q, :from, :parts, :tables)

    # what an expression is of a number: the 8-bit tables
    def self.value(e, x)
      v = ->(i) { value(e[i], x) }
      case e[0]
      when :in then x
      when :const then e[1]
      when :add then v[1] + v[2]
      when :sub then v[1] - v[2]
      when :mul then v[1] * v[2]
      when :div then v[1] / v[2]
      when :max then [v[1], v[2]].max
      when :min then [v[1], v[2]].min
      when :neg then -v[1]
      when :sigmoid then 1 / (1 + Math.exp(-v[1]))
      when :exp then Math.exp(v[1])
      when :erf then Math.erf(v[1])
      else raise CV::Error, "#{e[0]} of an 8-bit value"
      end
    end

    # where vlut32 finds byte b of a vector: its index's bit 6 is the byte of a halfword; from 128 on, nowhere
    def self.lookup(byte) = byte >> 1 | (byte & 1) << 6

    TABLE = <<~'C'
      INL V table(V x, const V* t) {
        V r = Q6_Vb_vlut32_VbVbR(x, t[0], 0);
        r = Q6_Vb_vlut32or_VbVbVbR(r, x, t[0], 1); r = Q6_Vb_vlut32or_VbVbVbR(r, x, t[0], 2); r = Q6_Vb_vlut32or_VbVbVbR(r, x, t[0], 3);
        r = Q6_Vb_vlut32or_VbVbVbR(r, x, t[1], 4); r = Q6_Vb_vlut32or_VbVbVbR(r, x, t[1], 5);
        r = Q6_Vb_vlut32or_VbVbVbR(r, x, t[1], 6); return Q6_Vb_vlut32or_VbVbVbR(r, x, t[1], 7);
      }
    C

    # the C that loads vector h of four pixels of selection j: of each source block, the bytes that go to this one
    def self.select_c(j, leaf)
      width = leaf.q ? 1 : 2
      patterns = []
      entries = []
      first = [0]
      leaf.from.each_slice(32) do |lanes|
        lanes.each_with_index.group_by { |(part, c), _| [part, c / 32] }.each do |(part, block), at|
          bytes = Array.new(128, 0x80)
          at.each { |(_, c), lane| (0...128 / (32 * width)).each { |px| width.times { |b| bytes[(px * 32 + lane) * width + b] = lookup((px * 32 + c % 32) * width + b) } } }
          same = lanes.size == at.size && at.all? { |(_, c), lane| c % 32 == lane }
          used = bytes.reject { |b| b == 0x80 }.map { |b| 1 << (b >> 5) }.reduce(0, :|)
          entries << [part, block, same ? -1 : (patterns.index(bytes) || (patterns << bytes).size - 1), used]
        end
        first << entries.size
      end
      <<~C
        static const unsigned char bytes#{j}[][128] __attribute__((aligned(128))) = {#{(patterns.empty? ? [[0]] : patterns).map { |p| "{#{p.join(",")}}" }.join(",\n")}};
        static const short entry#{j}[][4] = {#{entries.map { |e| "{#{e.join(",")}}" }.join(",")}}, first#{j}[] = {#{first.join(",")}}; /* part, block, bytes, quarters */
        #{"static const char other[] = {#{leaf.tables.map { |t| t ? 1 : 0 }.join(",")}};" if leaf.tables}
        INL V select#{j}(const unsigned char* const* part, int cb, size_t at#{", const V* tables" if leaf.tables}) {
          V r = Q6_V_vzero();
          for (int e = first#{j}[cb]; e < first#{j}[cb + 1]; e++) {
            const short* s = entry#{j}[e];
            V v = *(const UV*)(part[s[0]] + (size_t)s[1] * #{leaf.geom.p * 32 * width} + at);
            #{"if (other[s[0]]) v = table(v, tables + 2 * s[0]);" if leaf.tables}
            if (s[2] < 0) return v;
            const V x = *(const V*)bytes#{j}[s[2]];
            if (s[3] & 1) r = Q6_Vb_vlut32or_VbVbVbR(r, x, v, 0);
            if (s[3] & 2) r = Q6_Vb_vlut32or_VbVbVbR(r, x, v, 1);
            if (s[3] & 4) r = Q6_Vb_vlut32or_VbVbVbR(r, x, v, 2);
            if (s[3] & 8) r = Q6_Vb_vlut32or_VbVbVbR(r, x, v, 3);
          }
          return r;
        }
      C
    end

    # 8 bits -> float32, exactly: 256 + v is v in a float's mantissa
    FLOATS = <<~'C'
      INL V one8(V w, V zero, V scale) { return s_of(Q6_Vqf32_vmpy_VsfVsf(s_of(Q6_Vqf32_vsub_VsfVsf(Q6_V_vor_VV(w, Q6_V_vsplat_R(0x43800000)), zero)), scale)); }
      INL void floats8(V x, float zero, float scale, V* o) { /* the even and the odd channels of two pixels, then of the next two */
        const W2 w = Q6_Wuh_vunpack_Vub(x);
        const V z = qsplat(256.0f + zero), s = qsplat(scale), mask = Q6_V_vsplat_R(0x7F8000);
        for (int k = 0; k < 2; k++) {
          const V h = k ? Q6_V_hi_W(w) : Q6_V_lo_W(w);
          o[2 * k] = one8(Q6_V_vand_VV(Q6_Vw_vasl_VwR(h, 15), mask), z, s); o[2 * k + 1] = one8(Q6_V_vand_VV(Q6_Vuw_vlsr_VuwR(h, 1), mask), z, s);
        }
      }
      INL void floats16(V a, V b, V* o) {
        const V one = Q6_Vh_vsplat_R(0x3C00);
        const W2 p = Q6_Wqf32_vmpy_VhfVhf(a, one), q = Q6_Wqf32_vmpy_VhfVhf(b, one);
        o[0] = s_of(Q6_V_lo_W(p)); o[1] = s_of(Q6_V_hi_W(p)); o[2] = s_of(Q6_V_lo_W(q)); o[3] = s_of(Q6_V_hi_W(q));
      }
    C

    # y = expr(leaves), of y's pixels; quant: y in 8 bits. Parameters: y, then each leaf's regions
    def self.elementwise(y, leaves, expr, quant = nil)
      width = y.q ? 1 : 2
      alone = leaves.size == 1 && leaves[0].kind != :channel ? leaves[0] : nil
      copied = alone && expr == [:in, 0] && (alone.q == quant || alone.tables)
      table = alone && quant && alone.q && !copied
      sizes = [y.bytes] + leaves.flat_map { |l| l.kind == :channel ? [y.cb * 256] : l.kind == :select ? l.parts.map(&:bytes) : [l.geom.bytes] }
      sizes << 256 if table
      sizes << 256 * alone.parts.size if copied && alone.tables
      more = +""
      more << OPS::PRELUDE << FLOATS << (OPS.uses_more(expr)) << (quant ? C8.to_words(*quant) : "") unless copied || table
      more << TABLE if table || alone&.tables
      head = +""
      arg = 0
      loads = leaves.each_with_index.map do |l, j|
        a = (arg += 1)
        w = l.q ? 1 : 2
        if l.kind == :select
          arg += l.parts.size - 1
          more << select_c(j, l)
          head << "const unsigned char* const part#{j}[] = {#{(a..arg).map { |k| "a#{k}" }.join(", ")}};\n"
          next ->(h) { "select#{j}(part#{j}, cb, (size_t)px * #{32 * w} + #{h * 128}#{", (const V*)a#{arg + 1}" if l.tables})" }
        end
        next a if l.kind == :channel

        if l.kind == :pixel # the pixel of each of four pixels' images, or of the only one
          head << "const unsigned char* one#{j} = a#{a} + (size_t)cb * #{l.geom.p * 32 * w};\n"
          px = ->(k) { l.geom.n == 1 ? "*(const UV*)one#{j}" : "*(const UV*)(one#{j} + (px + #{k} < PIXELS ? (px + #{k}) / HW : IMAGES - 1) * #{32 * w})" }
          next l.q ? ->(_) { "quarters(#{(0..3).map(&px).join(", ")})" } : ->(h) { "halves(#{px[2 * h]}, #{px[2 * h + 1]})" }
        end
        head << "const unsigned char* in#{j} = a#{a} + ((size_t)cb * #{l.geom.p} + run * 32) * #{32 * w};\nfetch(in#{j} + #{1024 * w}, 128, #{8 * w});\n"
        ->(h) { "*(const UV*)(in#{j} + i * #{128 * w} + #{h * 128})" }
      end
      unit =
        if copied
          (0...width).map { |h| "y[i * #{width} + #{h}] = #{loads[0][h]};" }.join("\n")
        elsif table
          "y[i] = table(#{loads[0][0]}, (const V*)a#{arg + 1});"
        else
          got = leaves.each_with_index.map do |l, j|
            next "" if l.kind == :channel
            next "V x#{j}[4]; floats8(#{loads[j][0]}, #{OPS.fmt(l.q[1])}, #{OPS.fmt(l.q[0])}, x#{j});" if l.q

            "V x#{j}[4]; floats16(#{loads[j][0]}, #{loads[j][1]}, x#{j});"
          end
          out = (0..3).map do |k|
            c, f = OPS.q_expr(expr, leaves.each_with_index.map { |l, j| l.kind == :channel ? "((const V*)a#{loads[j]})[cb * 2 + #{k % 2}]" : "x#{j}[#{k}]" })
            "const V r#{k} = #{quant ? "words(#{f == :sf ? c : "s_of(#{c})"})" : f == :qf ? c : "q_of(#{c})"};"
          end
          got.join("\n") + "\n" + out.join("\n") + "\n" +
            (quant ? "y[i] = Q6_Vub_vpack_VhVh_sat(Q6_Vh_vsat_VwVw(r3, r2), Q6_Vh_vsat_VwVw(r1, r0));"
                   : "y[2 * i] = Q6_Vhf_equals_Wqf32(Q6_W_vcombine_VV(r1, r0)); y[2 * i + 1] = Q6_Vhf_equals_Wqf32(Q6_W_vcombine_VV(r3, r2));")
        end
      runs = (y.pixels + 31) / 32
      types = ["unsigned char"] * sizes.size
      CV.hvx("nx_#{table ? "table" : copied ? "select" : "map"}#{"_q8" if y.q}_#{y}", { PIXELS: y.pixels, IMAGES: y.n, HW: y.h * y.w, RUNS: runs }, more, sizes, types,
             y.cb * runs, y.cb * runs * 1024 * (copied || table ? 1 : 1 + leaves.size), <<~C)
               const int cb = u / RUNS, run = u % RUNS;
               #{head}
               V* y = (V*)(a0 + ((size_t)cb * #{y.p} + run * 32) * #{32 * width});
               for (int i = 0; i < 8 && run * 32 + i * 4 < PIXELS; i++) {
                 const int px = run * 32 + i * 4; (void)px;
                 #{unit}
               }
             C
    end

    # the 256 results of an expression of one 8-bit value, as TABLE's two vectors
    def self.pack_table(expr, from, to)
      out = Array.new(256)
      256.times do |v|
        r = value(expr, (v - from[1]) * from[0]) / to[0]
        out[v / 128 * 128 + (v % 128 < 64 ? v % 128 * 2 : (v % 128 - 64) * 2 + 1)] = (r.round(half: :even) + to[1]).clamp(0, 255)
      end
      out.pack("C*")
    end

    # a float32 for each channel -> two vectors a block, the even and the odd channels, twice
    def self.pack_channels(vals)
      vals.each_slice(32).map { |s| [0, 1].map { |o| Array.new(16) { |i| s[2 * i + o] || 0.0 } * 2 }.flatten.pack("e*") }.join
    end

    # over a pixel's channels: f of 16 lanes, each half of a vector on its own; the floats of block cb of two pixels, 0 past channel C
    def self.lanes(c)
      keep = [0, 1].map { |o| (Array.new(16) { |i| (c - 1) % 32 >= 2 * i + o ? -1 : 0 } * 2).join(",") }
      <<~C
        #define ACROSS(v, OP) do { \\
            v = OP(v, __builtin_shufflevector(v, v, 8,9,10,11,12,13,14,15,0,1,2,3,4,5,6,7,24,25,26,27,28,29,30,31,16,17,18,19,20,21,22,23)); \\
            v = OP(v, __builtin_shufflevector(v, v, 4,5,6,7,0,1,2,3,12,13,14,15,8,9,10,11,20,21,22,23,16,17,18,19,28,29,30,31,24,25,26,27)); \\
            v = OP(v, __builtin_shufflevector(v, v, 2,3,0,1,6,7,4,5,10,11,8,9,14,15,12,13,18,19,16,17,22,23,20,21,26,27,24,25,30,31,28,29)); \\
            v = OP(v, __builtin_shufflevector(v, v, 1,0,3,2,5,4,7,6,9,8,11,10,13,12,15,14,17,16,19,18,21,20,23,22,25,24,27,26,29,28,31,30)); \\
          } while (0)
        static const int keep[2][32] __attribute__((aligned(128))) = {{#{keep[0]}}, {#{keep[1]}}};
        INL void block(vf* x, V v, int cb) {
          const W2 w = Q6_Wqf32_vmpy_VhfVhf(v, Q6_Vh_vsplat_R(0x3C00));
          x[0] = (vf)s_of(Q6_V_lo_W(w)); x[1] = (vf)s_of(Q6_V_hi_W(w));
          if (cb == CB - 1) for (int k = 0; k < 2; k++) x[k] = (vf)Q6_V_vand_VV((V)x[k], *(const V*)keep[k]);
        }
        INL V halfs(vf e, vf o) { return Q6_Vhf_equals_Wqf32(Q6_W_vcombine_VV(q_of((V)o), q_of((V)e))); }
      C
    end

    # y = (x - mean) / sqrt(variance + eps) * scale + bias over a pixel's channels: parameters y, x, scale, bias (pack_channels'), fp16 maps
    def self.layer_norm(g, eps)
      CV.hvx("nx_px_norm_#{g}", { CB: g.cb, P: g.p, C: g.c }, OPS::PRELUDE + lanes(g.c), [g.bytes, g.bytes, g.cb * 256, g.cb * 256], ["unsigned char"] * 4,
             (g.pixels + 1) / 2, g.c * g.pixels * 2, <<~C)
               vf x[CB * 2], sum = vsplat(0.0f), sq = sum;
               for (int cb = 0; cb < CB; cb++) { block(x + 2 * cb, ((const V*)a1)[cb * (P / 2) + u], cb); sum += x[2 * cb] + x[2 * cb + 1]; }
               ACROSS(sum, VADD);
               const vf mean = sum * vsplat(#{OPS.fmt(1.0 / g.c)});
               for (int k = 0; k < CB * 2; k++) { const vf d = x[k] - mean; sq += d * d; }
               ACROSS(sq, VADD);
               /* less what the lanes past C added */
               const vf r = vrsqrt((sq - vsplat((float)(CB * 32 - C)) * mean * mean) * vsplat(#{OPS.fmt(1.0 / g.c)}) + vsplat(#{OPS.fmt(eps)}));
               for (int cb = 0; cb < CB; cb++) {
                 const vf *s = (const vf*)a2 + cb * 2, *b = (const vf*)a3 + cb * 2;
                 ((V*)a0)[cb * (P / 2) + u] = halfs((x[2 * cb] - mean) * r * s[0] + b[0], (x[2 * cb + 1] - mean) * r * s[1] + b[1]);
               }
             C
    end

    # over a pixel's channels, fp16 maps
    def self.softmax(g)
      CV.hvx("nx_px_softmax_#{g}", { CB: g.cb, P: g.p, C: g.c }, OPS::PRELUDE + lanes(g.c), [g.bytes, g.bytes], ["unsigned char"] * 2, (g.pixels + 1) / 2, g.c * g.pixels * 3, <<~'C')
        vf x[CB * 2], top = vsplat(-65504.0f), sum = vsplat(0.0f);
        for (int cb = 0; cb < CB; cb++) {
          block(x + 2 * cb, ((const V*)a1)[cb * (P / 2) + u], cb);
          for (int k = 0; k < 2; k++) {
            if (cb == CB - 1) x[2 * cb + k] = (vf)Q6_V_vor_VV((V)x[2 * cb + k], Q6_V_vand_VV(~*(const V*)keep[k], qsplat(-65504.0f)));
            top = VMAX(top, x[2 * cb + k]);
          }
        }
        ACROSS(top, VMAX);
        for (int k = 0; k < CB * 2; k++) { x[k] = (vf)s_of(qexp_s((V)VMAX(x[k] - top, vsplat(-80.0f)))); sum += x[k]; }
        ACROSS(sum, VADD);
        const vf r = (vf)s_of(qrecip_q(q_of((V)sum)));
        for (int cb = 0; cb < CB; cb++) ((V*)a0)[cb * (P / 2) + u] = halfs(x[2 * cb] * r, x[2 * cb + 1] * r);
      C
    end

    # an fp16 map's pixels as channels and its channels as pixels; units of a tile of 32 x 32
    def self.transpose(g)
      y = CV::Geom.new(g.pixels, 1, 1, g.c)
      CV.hvx("nx_px_turn_#{g}", { RUNS: g.p / 32, PI: g.p, PO: y.p }, "", [y.bytes, g.bytes], ["unsigned char"] * 2, g.cb * g.p / 32, g.cb * g.p * 32, <<~'C')
        const int cb = u / RUNS, run = u % RUNS;
        const V* x = (const V*)a1 + ((size_t)cb * PI + run * 32) / 2;
        V v[16], t[16];
        for (int i = 0; i < 16; i++) v[i] = x[i];
        for (int k = 0; k < 5; k++) { /* each moves a row index's highest bit to the lowest place of a column's */
          for (int i = 0; i < 8; i++) { const W2 w = Q6_W_vshuff_VVR(v[i + 8], v[i], -2); t[2 * i] = Q6_V_lo_W(w); t[2 * i + 1] = Q6_V_hi_W(w); }
          for (int i = 0; i < 16; i++) v[i] = t[i];
        }
        V* y = (V*)a0 + ((size_t)run * PO + cb * 32) / 2;
        for (int i = 0; i < 16; i++) y[i] = v[i];
      C
    end

    # pixels at of a map
    def self.pick(g, at)
      y = CV::Geom.new(g.c, 1, 1, at.size, g.q)
      w = g.q ? 32 : 64
      CV.hvx("nx_#{"q8_" if g.q}pick_#{g}", { PI: g.p, PO: y.p, N: at.size }, "static const int at[] = {#{at.join(",")}};\n", [y.bytes, g.bytes], ["unsigned char"] * 2, g.cb, g.cb * at.size * 32,
             "for (int i = 0; i < N; i++) memcpy(a0 + ((size_t)u * PO + i) * #{w}, a1 + ((size_t)u * PI + at[i]) * #{w}, #{w});\n")
    end
  end
end
