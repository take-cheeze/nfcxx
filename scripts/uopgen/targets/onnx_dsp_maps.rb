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

    # what an expression is of every fp16 value, in the order of their bits: read by vgather, so that sigmoid, exp and erf cost what
    # a load does and are rounded once. The region it is in while the program runs has room for the threads' results behind it
    FUNCTION_BYTES = 65_536 * 2
    GATHERED = 4 # vectors a thread gathers at a time
    FUNCTION_REGION = FUNCTION_BYTES + OPS::POOL * GATHERED * 128
    def self.function?(expr) = !(expr.flatten & %i[sigmoid exp erf]).empty?

    def self.pack_function(expr)
      vals = Array.new(65_536) do |b|
        e, m = b >> 10 & 31, b & 1023
        x = e.zero? ? m * 2.0**-24 : e == 31 ? 65_504.0 : (1024 + m) * 2.0**(e - 25)
        r = value(expr, b >= 0x8000 ? -x : x)
        r.nan? ? 0.0 : r.clamp(-65_504.0, 65_504.0)
      end
      CV.f16(vals.pack("e*")).pack("v*")
    end

    # the table from the weights into its region
    def self.load_function
      CV.finish("nx_function", CV::TYPES + "/* vtcm-resident: 0=1 */\n", [CV.param("unsigned char", FUNCTION_REGION, 0), CV.param("unsigned char", FUNCTION_BYTES, 1)],
                "V* y = (V*)data0_#{FUNCTION_REGION}; const V* x = (const V*)data1_#{FUNCTION_BYTES};\nfetch(x, 128, #{FUNCTION_BYTES / 128});\nfor (int i = 0; i < #{FUNCTION_BYTES / 128}; i++) y[i] = x[i];\n", 0)
    end

    # of(x, y, n, table, core): n <= GATHERED vectors of fp16 through the table. Not in VTCM (the host refused it): one by one
    def self.function_c(j)
      <<~C
        /* vtcm-resident: #{j}=1 */
        /* vtcm-page: #{j} */
        int g_in_vtcm(const void*);
        INL void of(const V* x, V* y, int n, const unsigned char* table, int core) {
          if (g_in_vtcm(table)) {
            V* t = (V*)(table + #{FUNCTION_BYTES}) + core * #{GATHERED};
            for (int i = 0; i < n; i++) {
              const W2 w = Q6_Wuw_vzxt_Vuh(x[i]); const V lo = Q6_V_lo_W(w), hi = Q6_V_hi_W(w);
              Q6_vgather_ARMWw(t + i, (int)(uintptr_t)table, #{FUNCTION_BYTES - 1}, Q6_W_vcombine_VV(Q6_Vw_vadd_VwVw(hi, hi), Q6_Vw_vadd_VwVw(lo, lo)));
            }
            for (int i = 0; i < n; i++) y[i] = *(volatile V*)(t + i);
          } else for (int i = 0; i < n * 64; i++) ((unsigned short*)y)[i] = ((const unsigned short*)table)[((const unsigned short*)x)[i]];
        }
      C
    end

    # what an expression is as x * k + b within lo .. hi, x its only map: [k, b, lo, hi], k and b a number for each of n channels; or nil.
    # leaves: numbers a channel, or nil for the map
    def self.linear(expr, leaves, n)
      lo = hi = nil
      while %i[max min].include?(expr[0]) && expr[2][0] == :const # (from outside in: a bound past an outer one does nothing)
        if expr[0] == :max then lo = [lo, expr[2][1]].compact.max
        else hi = [hi, expr[2][1]].compact.min
        end
        return nil if lo && hi && lo > hi

        expr = expr[1]
      end
      of = lambda do |e|
        case e[0]
        when :in then leaves[e[1]] ? [nil, leaves[e[1]]] : [[1.0] * n, [0.0] * n]
        when :const then [nil, [e[1]] * n]
        when :neg then of[e[1]]&.then { |k, b| [k&.map(&:-@), b.map(&:-@)] }
        when :add, :sub, :mul, :div
          p, q = of[e[1]], of[e[2]]
          next nil unless p && q

          (ka, a), (kb, b) = p, q

          sum = ->(x, y) { x && y ? x.zip(y).map { |i, j| i.send(e[0] == :add ? :+ : :-, j) } : x || y&.map { |j| e[0] == :add ? j : -j } }
          case e[0]
          when :mul
            next nil if ka && kb

            ka, a, b = kb, b, a if kb
            [ka&.zip(b)&.map { |i, j| i * j }, a.zip(b).map { |i, j| i * j }]
          when :div then kb || b.any?(&:zero?) ? nil : [ka&.zip(b)&.map { |i, j| i / j }, a.zip(b).map { |i, j| i / j }]
          else [sum[ka, kb], sum[a, b]]
          end
        end
      end
      k, b = of[expr]
      k && k.size == n && k.all? { |v| v.abs < 65_504 } ? [k, b, lo, hi] : nil
    end

    # y = x * k + b within lo .. hi: fp16 maps; parameters y, x's regions, then a block's 32 k in fp16, twice, and its b in float32, even and odd channels
    def self.scaled(y, leaf, lo, hi)
      sizes = [y.bytes] + (leaf.kind == :select ? leaf.parts.map(&:bytes) : [leaf.geom.bytes]) + [y.cb * 128, y.cb * 256]
      runs = (y.pixels + 31) / 32
      n = sizes.size
      select = leaf.kind == :select
      bound = ->(v) { "Q6_Vh_vsplat_R(#{CV.f16([v.clamp(-65_504.0, 65_504.0)].pack("e"))[0]})" }
      CV.hvx("nx_map_#{y}", { PIXELS: y.pixels, RUNS: runs }, select ? select_c(0, leaf) : "", sizes, ["unsigned char"] * n, y.cb * runs, y.cb * runs * 2048, <<~C, shares: select ? [] : [1])
        const int cb = u / RUNS, run = u % RUNS;
        const V k = ((const V*)a#{n - 2})[cb], b0 = ((const V*)a#{n - 1})[2 * cb], b1 = ((const V*)a#{n - 1})[2 * cb + 1];
        #{select ? "const unsigned char* const part0[] = {#{(1..n - 3).map { |j| "a#{j}" }.join(", ")}};" : "const V* x = (const V*)a1 + ((size_t)cb * #{leaf.geom.p} + run * 32) / 2;\nfetch(x + 16, 128, 16);"}
        V* y = (V*)a0 + ((size_t)cb * #{y.p} + run * 32) / 2;
        for (int i = 0; i < 16; i++) {
          const W2 w = Q6_Wqf32_vmpy_VhfVhf(#{select ? "select0(part0, cb, ((size_t)run * 32 + 2 * i) * 64)" : "x[i]"}, k);
          V v = Q6_Vhf_equals_Wqf32(Q6_W_vcombine_VV(Q6_Vqf32_vadd_Vqf32Vsf(Q6_V_hi_W(w), b1), Q6_Vqf32_vadd_Vqf32Vsf(Q6_V_lo_W(w), b0)));
          #{"v = Q6_Vhf_vmax_VhfVhf(v, #{bound[lo]});" if lo}
          #{"v = Q6_Vhf_vmin_VhfVhf(v, #{bound[hi]});" if hi}
          y[i] = v;
        }
      C
    end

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

    # for a vgather of a map's last block: the lanes past channel c all hold one number, and 64 reads of one bank of the VTCM take as many
    # turns (twice the time for a map of 144 channels), so they get numbers that lie side by side in the table
    def self.apart_c(c)
      <<~C
        static const short used[64] __attribute__((aligned(128))) = {#{(Array.new(32) { |i| i <= (c - 1) % 32 ? -1 : 0 } * 2).join(",")}};
        static const short others[64] __attribute__((aligned(128))) = {#{Array.new(64) { |i| 0x3C00 + i }.join(",")}};
        INL V apart(V x) { const V k = *(const V*)used; return Q6_V_vor_VV(Q6_V_vand_VV(x, k), Q6_V_vand_VV(*(const V*)others, ~k)); }
      C
    end

    # is it an fp16 map's function that is read from a table?
    def self.function_of?(leaves, expr, quant) = leaves.size == 1 && %i[map select].include?(leaves[0].kind) && quant.nil? && leaves[0].q.nil? && function?(expr)

    # y = expr(leaves), of y's pixels; quant: y in 8 bits. Parameters: y, then each leaf's regions
    def self.elementwise(y, leaves, expr, quant = nil)
      width = y.q ? 1 : 2
      alone = leaves.size == 1 && leaves[0].kind != :channel ? leaves[0] : nil
      copied = alone && expr == [:in, 0] && (alone.q == quant || alone.tables)
      table = alone && quant && alone.q && !copied
      gathered = function_of?(leaves, expr, quant)
      sizes = [y.bytes] + leaves.flat_map { |l| l.kind == :channel ? [y.cb * 256] : l.kind == :select ? l.parts.map(&:bytes) : [l.geom.bytes] }
      sizes << 256 if table
      sizes << FUNCTION_REGION if gathered
      sizes << 256 * alone.parts.size if copied && alone.tables
      more = +""
      more << OPS::PRELUDE << FLOATS << (OPS.uses_more(expr)) << (quant ? C8.to_words(*quant) : "") unless copied || table || gathered
      more << function_c(sizes.size - 1) if gathered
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
      shares = leaves.each_index.select { |j| leaves[j].kind == :map && !leaves[j].q.nil? == !!y.q  && leaves[j].geom.bytes == y.bytes }.map { |j| 1 + leaves[0...j].sum { |l| l.kind == :select ? l.parts.size : 1 } }
      if gathered
        more << apart_c(y.c) if y.c % 32 != 0
        return CV.hvx("nx_map_#{y}", { PIXELS: y.pixels, RUNS: runs, CB: y.cb }, more, sizes, types, y.cb * runs, y.cb * runs * 1024, <<~C, shares: shares)
          const int cb = u / RUNS, run = u % RUNS, n = PIXELS - run * 32 < 32 ? (PIXELS - run * 32 + 1) / 2 : 16;
          #{head}
          V x[#{GATHERED}], *y = (V*)(a0 + ((size_t)cb * #{y.p} + run * 32) * 64);
          for (int i = 0; i < n; i += #{GATHERED}) {
            const int px = run * 32 + i * 2, m = n - i < #{GATHERED} ? n - i : #{GATHERED}; (void)px;
            for (int k = 0; k < m; k++) x[k] = #{alone.kind == :map ? "#{"cb == CB - 1 ? apart(((const V*)in0)[i + k]) : " if y.c % 32 != 0}((const V*)in0)[i + k]" : "select0(part0, cb, ((size_t)px + 2 * k) * 64)"};
            of(x, y + i, m, a#{sizes.size - 1}, #{OPS.threads(y.cb * runs, y.cb * runs * 1024).positive? ? "core" : "0"});
          }
        C
      end
      CV.hvx("nx_#{table ? "table" : copied ? "select" : "map"}#{"_q8" if y.q}_#{y}", { PIXELS: y.pixels, IMAGES: y.n, HW: y.h * y.w, RUNS: runs }, more, sizes, types,
             y.cb * runs, y.cb * runs * 1024 * (copied || table ? 1 : 1 + leaves.size), <<~C, shares: shares)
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

    # over a pixel's channels: f of 16 lanes, each half of a vector on its own; the lanes of a map's last block that are channels
    def self.lanes(c)
      <<~C
        #define ACROSS(v, OP) do { \\
            v = OP(v, __builtin_shufflevector(v, v, 8,9,10,11,12,13,14,15,0,1,2,3,4,5,6,7,24,25,26,27,28,29,30,31,16,17,18,19,20,21,22,23)); \\
            v = OP(v, __builtin_shufflevector(v, v, 4,5,6,7,0,1,2,3,12,13,14,15,8,9,10,11,20,21,22,23,16,17,18,19,28,29,30,31,24,25,26,27)); \\
            v = OP(v, __builtin_shufflevector(v, v, 2,3,0,1,6,7,4,5,10,11,8,9,14,15,12,13,18,19,16,17,22,23,20,21,26,27,24,25,30,31,28,29)); \\
            v = OP(v, __builtin_shufflevector(v, v, 1,0,3,2,5,4,7,6,9,8,11,10,13,12,15,14,17,16,19,18,21,20,23,22,25,24,27,26,29,28,31,30)); \\
          } while (0)
        static const short keep[64] __attribute__((aligned(128))) = {#{(Array.new(32) { |i| i <= (c - 1) % 32 ? -1 : 0 } * 2).join(",")}};
        /* the sum of a vector's channels, from the even ones' and the odd ones' sums */
        INL V total(V even, V odd) { vf v = (vf)s_of(Q6_Vqf32_vadd_Vqf32Vqf32(even, odd)); ACROSS(v, VADD); return (V)v; }
        INL V half_of(V x) { return Q6_Vhf_equals_Wqf32(Q6_W_vcombine_VV(q_of(x), q_of(x))); } /* a pixel's float for all its channels */
      C
    end

    # y = (x - mean) / sqrt(variance + eps) * scale + bias over a pixel's channels: parameters y, x, scale, bias (pack_channels'), fp16 maps.
    # The sums are kept in qf32, everything a value goes through in fp16
    def self.layer_norm(g, eps)
      CV.hvx("nx_px_norm_#{g}", { CB: g.cb, P: g.p, C: g.c }, OPS::PRELUDE + lanes(g.c), [g.bytes, g.bytes, g.cb * 256, g.cb * 256], ["unsigned char"] * 4,
             (g.pixels + 1) / 2, g.c * g.pixels * 2, <<~C, shares: [1])
               const V one = Q6_Vh_vsplat_R(0x3C00), n = qsplat(#{OPS.fmt(1.0 / g.c)});
               V x[CB], s0 = Q6_V_vzero(), s1 = s0, q0 = s0, q1 = s0;
               for (int cb = 0; cb < CB; cb++) {
                 V v = ((const V*)a1)[cb * (P / 2) + u];
                 if (cb == CB - 1) v = Q6_V_vand_VV(v, *(const V*)keep);
                 x[cb] = v;
                 const W2 a = Q6_Wqf32_vmpy_VhfVhf(v, one), b = Q6_Wqf32_vmpy_VhfVhf(v, v);
                 s0 = Q6_Vqf32_vadd_Vqf32Vqf32(s0, Q6_V_lo_W(a)); s1 = Q6_Vqf32_vadd_Vqf32Vqf32(s1, Q6_V_hi_W(a));
                 q0 = Q6_Vqf32_vadd_Vqf32Vqf32(q0, Q6_V_lo_W(b)); q1 = Q6_Vqf32_vadd_Vqf32Vqf32(q1, Q6_V_hi_W(b));
               }
               const V mean = s_of(Q6_Vqf32_vmpy_VsfVsf(total(s0, s1), n)), square = s_of(Q6_Vqf32_vmpy_VsfVsf(total(q0, q1), n));
               const V var = s_of(Q6_Vqf32_vsub_Vqf32Vqf32(q_of(square), Q6_Vqf32_vmpy_VsfVsf(mean, mean)));
               const V r = half_of((V)vrsqrt(VMAX((vf)var, vsplat(0.0f)) + vsplat(#{OPS.fmt(eps)})));
               for (int cb = 0; cb < CB; cb++) {
                 const V *s = (const V*)a2 + cb * 2, *b = (const V*)a3 + cb * 2;
                 const W2 a = Q6_Wqf32_vmpy_VhfVhf(x[cb], one);
                 const V d = Q6_Vhf_equals_Wqf32(Q6_W_vcombine_VV(Q6_Vqf32_vsub_Vqf32Vsf(Q6_V_hi_W(a), mean), Q6_Vqf32_vsub_Vqf32Vsf(Q6_V_lo_W(a), mean)));
                 const V k = Q6_Vhf_equals_Wqf32(Q6_W_vcombine_VV(q_of(s[1]), q_of(s[0])));
                 const W2 y = Q6_Wqf32_vmpy_VhfVhf(Q6_Vhf_equals_Wqf32(Q6_Wqf32_vmpy_VhfVhf(d, r)), k);
                 ((V*)a0)[cb * (P / 2) + u] = Q6_Vhf_equals_Wqf32(Q6_W_vcombine_VV(Q6_Vqf32_vadd_Vqf32Vsf(Q6_V_hi_W(y), b[1]), Q6_Vqf32_vadd_Vqf32Vsf(Q6_V_lo_W(y), b[0])));
               }
             C
    end

    # over a pixel's channels, fp16 maps: parameters y, x and exp's table (pack_function)
    def self.softmax(g)
      units, work = (g.pixels + 1) / 2, g.c * g.pixels * 3
      CV.hvx("nx_px_softmax_#{g}", { CB: g.cb, P: g.p, C: g.c, CORE: OPS.threads(units, work).positive? ? "core" : "0" }, OPS::PRELUDE + lanes(g.c) + function_c(2) + apart_c(g.c), [g.bytes, g.bytes, FUNCTION_REGION],
             ["unsigned char"] * 3, units, work, <<~C, shares: [1])
               const V one = Q6_Vh_vsplat_R(0x3C00), least = Q6_Vh_vsplat_R(0xFBFF);
               V x[CB], e[CB], t = least;
               for (int cb = 0; cb < CB; cb++) {
                 V v = ((const V*)a1)[cb * (P / 2) + u];
                 if (cb == CB - 1) { const V k = *(const V*)keep; v = Q6_V_vor_VV(Q6_V_vand_VV(v, k), Q6_V_vand_VV(least, ~k)); }
                 x[cb] = v;
                 t = Q6_Vhf_vmax_VhfVhf(t, v);
               }
               const W2 w = Q6_Wqf32_vmpy_VhfVhf(t, one);
               vf top = VMAX((vf)s_of(Q6_V_lo_W(w)), (vf)s_of(Q6_V_hi_W(w)));
               ACROSS(top, VMAX);
               V s0 = Q6_V_vzero(), s1 = s0;
               for (int cb = 0; cb < CB; cb++) {
                 const W2 a = Q6_Wqf32_vmpy_VhfVhf(x[cb], one);
                 x[cb] = Q6_Vhf_equals_Wqf32(Q6_W_vcombine_VV(Q6_Vqf32_vsub_Vqf32Vsf(Q6_V_hi_W(a), (V)top), Q6_Vqf32_vsub_Vqf32Vsf(Q6_V_lo_W(a), (V)top)));
               }
               if (C % 32) x[CB - 1] = apart(x[CB - 1]);
               for (int cb = 0; cb < CB; cb += #{GATHERED}) of(x + cb, e + cb, CB - cb < #{GATHERED} ? CB - cb : #{GATHERED}, a2, CORE);
               if (C % 32) e[CB - 1] = Q6_V_vand_VV(e[CB - 1], *(const V*)keep);
               for (int cb = 0; cb < CB; cb++) {
                 const W2 a = Q6_Wqf32_vmpy_VhfVhf(e[cb], one);
                 s0 = Q6_Vqf32_vadd_Vqf32Vqf32(s0, Q6_V_lo_W(a)); s1 = Q6_Vqf32_vadd_Vqf32Vqf32(s1, Q6_V_hi_W(a));
               }
               const V r = half_of(s_of(qrecip_q(q_of(total(s0, s1)))));
               for (int cb = 0; cb < CB; cb++) ((V*)a0)[cb * (P / 2) + u] = Q6_Vhf_equals_Wqf32(Q6_Wqf32_vmpy_VhfVhf(e[cb], r));
             C
    end

    # an fp16 map's pixels as channels and its channels as pixels; units of a tile of 32 x 32
    def self.transpose(g)
      y = CV::Geom.new(g.pixels, 1, 1, g.c)
      CV.hvx("nx_px_turn_#{g}", { RUNS: g.p / 32, PI: g.p, PO: y.p }, CV.turn(4, 2) + CV.turn(8, 2), [y.bytes, g.bytes], ["unsigned char"] * 2, g.cb * g.p / 32, g.cb * g.p * 32, <<~'C')
        const int cb = u / RUNS, run = u % RUNS;
        const V* x = (const V*)a1 + ((size_t)cb * PI + run * 32) / 2;
        /* five steps, each moving a row index's highest bit to the lowest place of a column's: three of 8 vectors, two of 4 */
        V t[16];
        for (int g = 0; g < 2; g++) turn8(x + g, 2, t + g * 8, 1);
        V* y = (V*)a0 + ((size_t)run * PO + cb * 32) / 2;
        for (int g = 0; g < 4; g++) turn4(t + g, 4, y + g * 4, 1);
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
