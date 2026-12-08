# frozen_string_literal: true
# Metis program emitter: the lowered IR (metis_lower.rb) -> one AxScript program (Python source for the Voyager SDK's
# alto compiler) plus its named constant tensors. A port of mtg/metis.py's Emitter; the program text and every
# constant compare exactly with it.
#
# The program takes BB images per call. Ops whose maps are large run one image at a time; later ops run on groups of
# images (B28 while >= 28 px, HALF while >= 14 px, then BB), so the weights of the deep, small-spatial layers are
# loaded into the IMC once per group. Segments are cut where exactly one tensor is live; their outputs are gathered
# in L2. The device ops it calls live in mtg's fused_conv.py (slot_conv, res_conv, conv1x1_bias, binary_chain, ...).
require_relative "metis_lower"

module UopGen
  module MetisGen
    module Pack
      module_function

      # (Co, Ci, kh, kw) -> (OB*icr, kh, kw', Ci, 64): the layout a conv op loads into the IMC (ICR replicas shifted by
      # stride columns)
      def weight(w, icr = 1, stride = 1)
        co, ci, kh, kw = w.shape
        nkx = icr > 1 ? kw + (icr - 1) * stride : kw
        nob = icr * co / 64
        out = Array.new(nob * kh * nkx * ci * 64, 0)
        wd = w.data
        q = 0
        nob.times do |b|
          kh.times do |y|
            nkx.times do |x|
              ci.times do |i|
                64.times do |o|
                  f = b * 64 + o
                  r, c = f.divmod(co)
                  kx = x - r * stride
                  out[q] = wd[((c * ci + i) * kh + y) * kw + kx] if kx >= 0 && kx < kw
                  q += 1
                end
              end
            end
          end
        end
        ND.new("int8", [nob, kh, nkx, ci, 64], out)
      end

      # (64, 4, k, k) -> swICR (8 replicas, k, 2 packed columns, 64 packed channels, 64 oc): replica r computes output
      # x = 8j + r, whose window starts at packed pixel 16j + 2r
      def stem_sw(w4)
        co, _, kh, kw = w4.shape
        raise Error, "stem weight #{w4.shape}" unless co == 64 && kw <= 7
        out = ND.zeros("int8", [8, kh, 2, 64, 64])
        8.times do |r|
          2.times do |kxp|
            16.times do |p|
              kx = 16 * kxp + p - 2 * r
              next unless kx >= 0 && kx < kw
              kh.times do |y|
                4.times do |c|
                  64.times { |o| out[r, y, kxp, p * 4 + c, o] = w4[o, c, y, kx] }
                end
              end
            end
          end
        end
        out
      end

      def block_any?(w, b, ib)
        _, ci, kh, kw = w.shape
        kk = kh * kw
        64.times do |o|
          row = ((b * 64 + o) * ci + ib * 64) * kk
          return true if w.data[row, 64 * kk].any? { |v| v != 0 }
        end
        false
      end

      # dense (Co, Ci, k, k) slice [o0, o1) x [i0, i1)
      def sub(w, o0, o1, i0, i1)
        _, ci, kh, kw = w.shape
        kk = kh * kw
        data = []
        (o0...o1).each { |o| data.concat(w.data[(o * ci + i0) * kk, (i1 - i0) * kk]) }
        ND.new("int8", [o1 - o0, i1 - i0, kh, kw], data)
      end

      # grouped / depthwise weight (Co, Ci/g, k, k) -> [[first output block, dense op weight, first input block, IB]]
      def group_ops(w, groups)
        co, gi, kh, kw = w.shape
        go = co / groups
        kk = kh * kw
        if (gi % 64).zero?
          return (0...groups).map { |g| [g * go / 64, w.rows(g * go, (g + 1) * go), g * gi / 64, gi / 64] }
        end
        raise Error, "group widths #{gi} / #{go}" unless gi == go && (64 % gi).zero?
        (0...(co / 64)).map do |b|
          dense = ND.zeros("int8", [64, 64, kh, kw])
          64.times do |o|
            g = o / go
            src = w.data[(b * 64 + o) * gi * kk, gi * kk]
            dense.data[(o * 64 + g * gi) * kk, gi * kk] = src
          end
          [b, dense, b, 1]
        end
      end

      # block-sparse dense weight -> ops like group_ops: per output block the range of input blocks holding its nonzero
      # weights; consecutive output blocks with the same range share one op
      def sparse_ops(w)
        co, ci = w.shape
        ranges = (0...(co / 64)).map do |b|
          nz = (0...(ci / 64)).select { |ib| block_any?(w, b, ib) }
          nz = [0] if nz.empty?
          [nz[0], nz[-1] + 1]
        end
        out = []
        b = 0
        while b < ranges.size
          e = b
          e += 1 while e + 1 < ranges.size && ranges[e + 1] == ranges[b]
          i0, i1 = ranges[b]
          out << [b, sub(w, b * 64, (e + 1) * 64, i0 * 64, i1 * 64), i0, i1 - i0]
          b = e + 1
        end
        out
      end

      # conv weight reading a tensor at channel blocks [off, off + cb) of a `total`-block buffer
      def widen(w, off, total)
        co, ci, kh, kw = w.shape
        return w if off.zero? && ci == total * 64
        out = ND.zeros("int8", [co, total * 64, kh, kw])
        kk = kh * kw
        co.times { |o| out.data[(o * total * 64 + off * 64) * kk, ci * kk] = w.data[o * ci * kk, ci * kk] }
        out
      end

      # fused_conv.bias_block: R (Co,) -> (OB, 64 in lanes, 64 out lanes) whose lane sums are R
      def bias_block(rows)
        r = rows.data
        ob = r.size / 64
        out = Array.new(ob * 64 * 64)
        ob.times do |b|
          64.times do |lane|
            64.times do |o|
              v = r[b * 64 + o]
              base = v.div(64)
              out[(b * 64 + lane) * 64 + o] = base + (lane < v - 64 * base ? 1 : 0)
            end
          end
        end
        raise Error, "bias row > 127" if out.any? { |v| v.abs > 127 }
        ND.new("int8", [ob, 64, 64], out)
      end

      # fused_conv.append_bias: (OB, 1, 1, CI, 64) -> (OB, 1, 1, CI + 64, 64)
      def append_bias(wpk, rows)
        ob, _, _, ci, = wpk.shape
        bb = bias_block(rows)
        data = []
        ob.times do |b|
          data.concat(wpk.data[b * ci * 64, ci * 64])
          data.concat(bb.data[b * 4096, 4096])
        end
        ND.new("int8", [ob, 1, 1, ci + 64, 64], data)
      end

      # fused_conv.pack_1x1_bias: (Co, C*64, 1, 1) + R -> (OB, (C+1)*64, 64)
      def p1x1_bias(w, rows)
        co, ci = w.shape
        ob = co / 64
        c = ci / 64
        bb = bias_block(rows)
        out = ND.zeros("int8", [ob, c + 1, 64, 64])
        ob.times do |b|
          c.times { |cb| 64.times { |lane| 64.times { |o| out[b, cb, lane, o] = w.data[(b * 64 + o) * ci + cb * 64 + lane] } } }
          out.data[(b * (c + 1) + c) * 4096, 4096] = bb.data[b * 4096, 4096]
        end
        out.reshape(ob, -1, 64)
      end

      # fused_conv.pack_res_weight: 1x1 (Co, CB*64, 1, 1) + identity tiles parts (n, Co) [+ R] -> (OB, n*(T[+1])*64, 64)
      def res_weight(w, parts, cb, rows = nil)
        co = w.shape[0]
        ob = co / 64
        t = cb + ob
        n = parts.shape[0]
        tt = t + (rows ? 1 : 0)
        out = ND.zeros("int8", [ob, n, tt, 64, 64])
        if rows
          bb = bias_block(rows)
          ob.times { |b| out.data[((b * n) * tt + t) * 4096, 4096] = bb.data[b * 4096, 4096] }
        end
        ci = w.shape[1]
        ob.times do |b|
          cb.times { |z| 64.times { |lane| 64.times { |o| out[b, 0, z, lane, o] = w.data[(b * 64 + o) * ci + z * 64 + lane] } } }
        end
        n.times do |r|
          ob.times { |b| 64.times { |lane| out[b, r, cb + b, lane, lane] = parts[r, b * 64 + lane] } }
        end
        out.reshape(ob, -1, 64)
      end
    end

    class Emitter
      DT = { "int8" => "int8x64", "float16" => "float16x64", "float32" => "float32x64" }.freeze
      OPTS = { "chunk" => 1 << 20, "chunk_s1" => 5 << 19, "dw_icr" => 2, "b28" => 4, "cut_homes" => true,
               "resize_scope" => "DDR" }.freeze

      attr_reader :ns, :segs, :xs

      # cache: packed weights by name, shared by emitters of one IR (they differ only in batching, metis_gen --fallbacks)
      def initialize(ir, max_batch = 1 << 30, opts = {}, cache = {})
        @ir = ir
        @ns = {}
        @cache = cache
        @max_batch = max_batch
        o = OPTS.merge(opts)
        @chunk, @chunk_s1, @dw_icr, @b28, @cut_homes, @resize_scope =
          o.values_at("chunk", "chunk_s1", "dw_icr", "b28", "cut_homes", "resize_scope")
        @homes = {} # tensor -> [key, block offset, total blocks]
        ir.ops.each do |op|
          next unless op.kind == "convres"
          src, idn = op.srcs
          cb = ir.t[src].c / 64
          ob = ir.t[op.name].c / 64
          key = "z_#{op.name}"
          @homes[src] = [key, 0, cb + ob]
          @homes[idn] = [key, cb, cb + ob]
        end
        ir.ops.each do |op|
          next unless op.kind == "conv" && op.a["rows"]
          s = op.srcs[0]
          @homes[s] = ["w2_#{s}", 0, 2] if ir.t[s].c == 64 && !@homes.key?(s)
        end
        ir.ops.each do |op| # concat parts write straight into the concat's buffer when that costs no reader anything
          next unless op.kind == "concat"
          total = ir.t[op.name].c / 64
          op.srcs.zip(op.a["offs"]).each do |s_, off|
            others = ir.consumers(s_).reject { |c| c.equal?(op) }
            if !@homes.key?(s_) && op.srcs.count(s_) == 1 && ir.producer(s_).kind != "slice" &&
               others.none? { |c| c.kind == "slice" } && others.all? { |c| Lower.is_1x1(c) }
              @homes[s_] = ["cat_#{op.name}", off, total]
            end
          end
        end
        ir.outputs.each { |t| raise Error, "output #{t} was given a slot" if @homes.key?(t) }
        @order = ir.ops.each_with_index.to_h { |op, i| [op.name, i] }
        @last_use = {}
        ir.ops.each_with_index { |op, i| op.srcs.each { |s| @last_use[root(s)] = i } }
      end

      def cached(key)
        @cache.key?(key) ? @cache[key] : (@cache[key] = yield)
      end

      def const(name, &) = (@ns[name] = cached(name, &))

      def root(t)
        p = @ir.producer(t)
        p.kind == "slice" ? root(p.srcs[0]) : t
      end

      # [[ops, batch]]: cuts only where one plain tensor is live
      def segments(bb, half)
        ir = @ir
        want = ir.ops[1..].map do |op|
          h = ([ir.t[op.name].h] + op.srcs.map { |s| ir.t[s].h }).max
          [@max_batch, if h >= 56 then 1 elsif h >= 28 then @b28 elsif h >= 14 then half else bb end].min
        end
        (want.size - 2).downto(0) { |i| want[i] = [want[i], want[i + 1]].min }
        segs = []
        cur = []
        batch = 1
        ir.ops[1..].each_with_index do |op, i|
          if !cur.empty? && want[i] > batch && cut_ok?(cur[-1])
            segs << [cur, batch]
            cur = []
            batch = want[i]
          end
          cur << op
        end
        segs << [cur, batch]
        out = []
        segs.each do |s, b|
          if !out.empty? && out[-1][1] == b
            out[-1] = [out[-1][0] + s, b]
          else
            out << [s, b]
          end
        end
        out
      end

      def cut_ok?(op)
        i = @order[op.name]
        live = {}
        @ir.ops[(i + 1)..].each { |o| o.srcs.each { |s| live[root(s)] = true if @order[s] <= i } }
        live.keys == [op.name] && op.kind != "slice" && (!@homes.key?(op.name) || @cut_homes) && @ir.t[op.name].dtype == "int8"
      end

      # ---------------------------------------------------------------------------------------------- buffers
      def alloc(lines, name, t, batch, blocks = nil, dtype = nil)
        lines << %(        #{name} = A.alloc_buffer((#{batch}, #{t.h}, #{t.w}, #{blocks || t.c / 64}), "#{DT[dtype || t.dtype]}", scope=A.L1))
      end

      def dst(lines, var, t, batch, sfx)
        ti = @ir.t[t]
        if @homes.key?(t)
          key, off, total = @homes[t]
          name = key + sfx
          unless @allocated[name]
            alloc(lines, name, ti, batch, total)
            @allocated[name] = true
          end
          var[t] = [name, off, total]
          return [name, off]
        end
        name = t + sfx
        alloc(lines, name, ti, batch)
        var[t] = [name, 0, ti.c / 64]
        [name, 0]
      end

      def place(lines, var, t, buf, batch, sfx)
        if @homes.key?(t)
          d, off = dst(lines, var, t, batch, sfx)
          lines << "        axol.atomic.strided_write(#{d}, #{buf}, offset=#{off}, dim=3)"
        else
          var[t] = [buf, 0, @ir.t[t].c / 64]
        end
      end

      def plain(var, t)
        buf, off, total = var[t]
        raise Error, "#{t} lives in a slot; needs a plain buffer" unless !@homes.key?(t) && off.zero? && total == [1, @ir.t[t].c / 64].max
        buf
      end

      # ---------------------------------------------------------------------------------------------- ops
      def emit(ops, batch, lines, var, sfx, base, bb)
        ops.each do |op|
          emit_op(op, batch, lines, var, sfx)
          next unless @ir.outputs.include?(op.name)
          o = "out#{@ir.outputs.index(op.name)}"
          lines << if batch == bb
                     "        axol.atomic.copy(#{plain(var, op.name)}, output=#{o})"
                   else
                     "        axol.atomic.strided_write(#{o}, #{plain(var, op.name)}, offset=#{base}, dim=0)"
                   end
        end
      end

      def f32s(vals) = ND.new("float32", [vals.size], vals)

      def bcf(x) = ND.full("float32", [1, 1, 1, 1, 64], MetisGen.f32(x))

      def emit_op(op, batch, lines, var, sfx)
        ir = @ir
        a = op.a
        n = op.name
        case op.kind
        when "conv"
          return conv(op, batch, lines, var, sfx) unless a["stem"]
          const("W_#{n}") { Pack.stem_sw(a["w"]) }
          @ns["M_#{n}"] = a["m"]
          @ns["B_#{n}"] = a["b"]
          st = a["stem"]
          lines << "        #{n}#{sfx} = cdc.convolution_dpu_chain(#{plain(var, op.srcs[0])}, W_#{n}, stride=(2, 1), padding=(0, 0), " \
                   "chain=#{chain(op)}, icr_factor=8, swicr=True, output=BufferInfo(shape=(#{batch}, #{st["oh"]}, #{st["ow"]}, 1), dtype='int8x64'))"
          place(lines, var, n, "#{n}#{sfx}", batch, sfx)
        when "convT" # one 1x1 conv per output phase (dy, dx), strided into the output
          k = a["stride"]
          sbuf, soff, total = var[op.srcs[0]]
          d, doff = dst(lines, var, n, batch, sfx)
          @ns["M_#{n}"] = a["m"]
          co, ci, kk, = a["w"].shape
          k.times do |dy|
            k.times do |dx|
              tag = "#{n}_#{dy}#{dx}"
              w1 = ND.new("int8", [co, ci, 1, 1], (0...(co * ci)).map { |j| a["w"].data[j * kk * kk + dy * kk + dx] })
              const("W_#{tag}") { Pack.weight(Pack.widen(w1, soff, total), 1, 1) }
              @ns["M_#{tag}"] = a["m"]
              @ns["B_#{tag}"] = f32s((0...co).map { |o| a["b"].data[(o * kk + dy) * kk + dx] })
              lines << "        fused_conv.slot_conv(#{sbuf}, W_#{tag}, (1, 1), (1, 1), (0, 0), #{chain(op, tag)}, 1, #{d}, #{doff}, " \
                       "out_stride=#{k}, out_py=#{dy}, out_px=#{dx})"
            end
          end
        when "convres"
          src, idn = op.srcs
          zb, zoff, = var[src]
          raise Error, "#{n}: src/identity not in one z" unless zoff.zero? && var[idn][0] == zb
          cb = ir.t[src].c / 64
          mb = a["rows"] ? 1 : 0
          const("W_#{n}") { Pack.res_weight(a["w"], a["kparts"], cb, a["rows"]) }
          @ns["M_#{n}"] = a["m"]
          @ns["B_#{n}"] = a["b"]
          d, doff = dst(lines, var, n, batch, sfx)
          lines << "        fused_conv.res_conv(#{zb}, W_#{n}, #{chain(op)}, #{a["kparts"].shape[0]}, #{cb}, #{d}, #{doff}, #{mb})"
        when "maxpool"
          p = a["p"]
          lines << "        #{n}#{sfx} = axol.atomic.pool(#{plain(var, op.srcs[0])}, pool_type=PoolType.MAX, kernel=(#{a["k"]}, #{a["k"]}), " \
                   "stride=(#{a["s"]}, #{a["s"]}), dilation=(1, 1), padding=(#{p}, #{p}), output=BufferInfo(dtype='int8x64'))"
          place(lines, var, n, "#{n}#{sfx}", batch, sfx)
        when "add"
          idn = a["identity"]
          br = a["branch"]
          idn, br = op.srcs.each_with_index.sort_by { |s, i| [ir.t[s].dtype == "int8" ? 0 : 1, i] }.map(&:first) if idn.nil?
          ib = plain(var, idn)
          if @last_use[root(idn)] != @order[n] || ir.outputs.include?(idn) || root(idn) != idn
            alloc(lines, "#{n}_id#{sfx}", ir.t[idn], batch)
            lines << "        axol.atomic.copy(#{ib}, output=#{n}_id#{sfx})"
            ib = "#{n}_id#{sfx}"
          end
          lines << "        add_op(#{ib}, #{float_rhs(lines, var, br, batch, sfx)})"
          place(lines, var, n, ib, batch, sfx)
        when "upsample"
          f = a["scale"]
          lines << "        #{n}#{sfx} = axol.atomic.upsample_nearest2d(#{plain(var, op.srcs[0])}, scale_factor=(#{f}, #{f}), " \
                   "output=BufferInfo(dtype='int8x64'))"
          place(lines, var, n, "#{n}#{sfx}", batch, sfx)
        when "concat"
          key = "cat_#{n}"
          name = key + sfx
          unless @allocated[name]
            alloc(lines, name, ir.t[n], batch)
            @allocated[name] = true
          end
          op.srcs.zip(a["offs"]).each do |s_, off|
            next if (@homes[s_] || [nil])[0] == key
            lines << "        axol.atomic.strided_write(#{name}, #{plain(var, s_)}, offset=#{off}, dim=3)"
          end
          var[n] = [name, 0, ir.t[n].c / 64]
        when "gap"
          t = ir.t[op.srcs[0]]
          lines << %(        #{n}_in#{sfx} = A.alloc_buffer((#{batch}, #{t.h}, #{t.w}, #{t.c / 64}), "int8x64", scope=A.L2))
          lines << "        axol.atomic.copy(#{plain(var, op.srcs[0])}, output=#{n}_in#{sfx})"
          int8 = a.fetch("out", "float32") == "int8"
          avg = int8 ? "#{n}_avg#{sfx}" : "#{n}#{sfx}"
          lines << "        #{avg} = axol.core.dwpu_pool(#{n}_in#{sfx}, pool_type=DwpuPoolType.AVERAGE, kernel=(#{t.h}, #{t.w}), " \
                   "stride=(1, 1), dilation=(1, 1), padding=(0, 0))"
          if int8 # max(avg, avg) = avg, then [add 128] [mul scale] -> int8
            alloc(lines, "#{n}_f#{sfx}", ir.t[n], batch, nil, "float32")
            lines << "        axol.atomic.copy(#{avg}, output=#{n}_f#{sfx})"
            ch = (a["in_off"] ? ["cdc.add(128.0)"] : []) + ["cdc.mul(#{MetisGen.py_repr(a["scale"])})"]
            alloc(lines, "#{n}#{sfx}", ir.t[n], batch)
            lines << "        fused_conv.binary_chain(#{n}_f#{sfx}, #{n}_f#{sfx}, cdc.ElementwiseOp.MAX, [#{ch.join(", ")}], #{n}#{sfx})"
          end
          var[n] = ["#{n}#{sfx}", 0, ir.t[n].c / 64]
        when "slice"
          var[n] = var[op.srcs[0]]
        when "dilate" # fill, then an identity 1x1 conv writing input pixel (i, j) to (lo + s i, lo + s j)
          t = ir.t[n]
          cb = t.c / 64
          lines << "        #{n}#{sfx} = axol.atomic.full(size=(#{batch}, #{t.h}, #{t.w}, #{cb}), fill_value=#{a["fill"]}, " \
                   "output=BufferInfo(dtype='int8x64', scope=A.L1))"
          eye = ND.zeros("int8", [t.c, t.c, 1, 1])
          t.c.times { |i| eye.data[i * t.c + i] = 1 }
          const("W_#{n}") { Pack.weight(eye, 1, 1) }
          @ns["M_#{n}"] = ND.full("float32", [t.c], 1.0)
          lines << "        fused_conv.slot_conv(#{plain(var, op.srcs[0])}, W_#{n}, (1, 1), (1, 1), (0, 0), [cdc.mul(M_#{n})], 1, #{n}#{sfx}, 0, " \
                   "out_stride=#{a["s"]}, out_py=#{a["lo"]}, out_px=#{a["lo"]})"
          place(lines, var, n, "#{n}#{sfx}", batch, sfx)
        when "attn" then attn(op, batch, lines, var, sfx)
        when "edgepad" # replicate the border pixel: along W, then along H
          x_ = plain(var, op.srcs[0])
          ti = ir.t[op.srcs[0]]
          cb = ti.c / 64
          lines << %(        #{n}_w#{sfx} = A.alloc_buffer((#{batch}, #{ti.h}, #{ti.w + 2}, #{cb}), "int8x64", scope=A.L1))
          [[x_, 1], ["axol.atomic.slice(#{x_}, dim=2, start=0, end=1)", 0],
           ["axol.atomic.slice(#{x_}, dim=2, start=#{ti.w - 1}, end=#{ti.w})", ti.w + 1]].each do |src_, off|
            lines << "        axol.atomic.strided_write(#{n}_w#{sfx}, #{src_}, offset=#{off}, dim=2)"
          end
          alloc(lines, "#{n}#{sfx}", ir.t[n], batch)
          [["#{n}_w#{sfx}", 1], ["axol.atomic.slice(#{n}_w#{sfx}, dim=1, start=0, end=1)", 0],
           ["axol.atomic.slice(#{n}_w#{sfx}, dim=1, start=#{ti.h - 1}, end=#{ti.h})", ti.h + 1]].each do |src_, off|
            lines << "        axol.atomic.strided_write(#{n}#{sfx}, #{src_}, offset=#{off}, dim=1)"
          end
          place(lines, var, n, "#{n}#{sfx}", batch, sfx)
        when "rsup" then rsup(op, batch, lines, var, sfx)
        when "resize"
          src = ir.t[op.srcs[0]]
          oh, ow = a["out_hw"]
          lines << %(        #{n}_in#{sfx} = A.alloc_buffer((#{batch}, #{src.h}, #{src.w}, #{src.c / 64}), "int8x64", scope=A.#{@resize_scope}))
          lines << "        axol.atomic.copy(#{plain(var, op.srcs[0])}, output=#{n}_in#{sfx})"
          lines << "        #{n}_l2#{sfx} = fused_conv.bilinear_resize_tiled(#{n}_in#{sfx}, (#{src.h}, #{src.w}), (#{oh}, #{ow}), " \
                   "align_corners=#{MetisGen.py_lit(a["align"])})"
          alloc(lines, "#{n}#{sfx}", ir.t[n], batch)
          lines << "        axol.atomic.copy(#{n}_l2#{sfx}, output=#{n}#{sfx})"
          place(lines, var, n, "#{n}#{sfx}", batch, sfx)
        when "mul"
          alloc(lines, "#{n}#{sfx}", ir.t[n], batch)
          lines << "        fused_conv.binary_chain(#{plain(var, op.srcs[0])}, #{float_rhs(lines, var, op.srcs[1], batch, sfx)}, " \
                   "cdc.ElementwiseOp.MUL, [cdc.mul(#{MetisGen.py_repr(a["scale"])})], #{n}#{sfx}, #{a["bcast"] ? 1 : 0})"
          place(lines, var, n, "#{n}#{sfx}", batch, sfx)
        else
          raise Error, "unknown op kind #{op.kind}"
        end
      end

      def attn(op, batch, lines, var, sfx)
        ir = @ir
        a = op.a
        n = op.name
        qt, kt, t = ir.t[op.srcs[0]], ir.t[op.srcs[1]], ir.t[n]
        heads = a["heads"]
        nq = qt.h * qt.w
        nk = kt.h * kt.w
        ctx = -(-nk / 64) * 64
        qb = qt.c / 64 / heads
        vb = t.c / 64 / heads
        mask = ND.zeros("int8", [nq, ctx / 64, 64])
        nq.times { |q| (nk...ctx).each { |j| mask.data[q * ctx + j] = -127 } }
        os = a["out_scale"]
        osv = os.is_a?(ND) ? os.data.map(&:to_f) : [os.to_f]
        oq = ND.zeros("float32", [2 * vb, 64])
        (vb * 64).times { |i| oq.data[(i / 64) * 2 * 64 + i % 64] = MetisGen.f32(osv.size == 1 ? osv[0] : osv[i]) }
        stack = ->(luts) { ND.new("float32", [luts.size, 64], luts.flat_map { |l| l.table.data }) }
        inv = a["_inv_l"] or raise Error, "#{n}: no reciprocal LUTs (graph.json inv_l)"
        @ns.merge!("SDQ_#{n}" => bcf(a["scale"]), "EXP_#{n}" => stack.call(a["exp_l"]), "INV_#{n}" => stack.call(inv),
                   "WQ_#{n}" => bcf(127.0), "ODQ_#{n}" => bcf(1 / 127.0), "ZP_#{n}" => bcf(0.0),
                   "QMIN_#{n}" => bcf(-128.0), "QMAX_#{n}" => bcf(127.0), "MASK_#{n}" => mask, "OQ_#{n}" => oq)
        alloc(lines, "#{n}#{sfx}", t, batch)
        c = ->(k, dt = "float32x64") { %(A.alloc_constant(#{k}_#{n}, "#{dt}")) }
        heads.times do |h|
          views = []
          op.srcs.zip([qb, qb, vb], [nq, nk, nk]).each_with_index do |(s_, nb, cnt), j|
            b_ = plain(var, s_)
            if heads > 1
              lines << "        #{n}_s#{h}#{j}#{sfx} = axol.atomic.slice(#{b_}, dim=3, start=#{h * nb}, end=#{(h + 1) * nb})"
              b_ = "#{n}_s#{h}#{j}#{sfx}"
            end
            lines << "        #{n}_r#{h}#{j}#{sfx} = axol.atomic.reshape(#{b_}, shape=(#{batch}, 1, #{cnt}, #{nb}))"
            v_ = "#{n}_r#{h}#{j}#{sfx}"
            if j.positive? && ctx > nk
              lines << "        #{n}_p#{h}#{j}#{sfx} = axol.aten.constant_pad_nd(#{v_}, (0, 0, 0, #{ctx - nk}), 0)"
              v_ = "#{n}_p#{h}#{j}#{sfx}"
            end
            views << v_
          end
          lines << "        #{n}_o#{h}#{sfx} = axol.core.scaled_dot_product_attention(#{views.join(", ")}, #{c.call("SDQ")}, " \
                   "#{c.call("EXP")}, #{c.call("INV")}, #{c.call("WQ")}, #{c.call("ZP")}, #{c.call("QMIN")}, #{c.call("QMAX")}, #{c.call("ODQ")}, " \
                   "#{c.call("ZP")}, #{c.call("ZP")}, #{c.call("MASK", "int8x64")}, is_causal=False, scale=1.0, " \
                   "use_newton_raphson=True, neg_exp_method=ChainedLUTMethod.ADDITIVE, " \
                   "inv_method=ChainedLUTMethod.ADDITIVE, attention_output_quantizer=#{c.call("OQ")})"
          lines << "        #{n}_o4#{h}#{sfx} = axol.atomic.reshape(#{n}_o#{h}#{sfx}, shape=(#{batch}, #{t.h}, #{t.w}, #{vb}))"
          lines << if heads > 1
                     "        axol.atomic.strided_write(#{n}#{sfx}, #{n}_o4#{h}#{sfx}, offset=#{h * vb}, dim=3)"
                   else
                     "        axol.atomic.copy(#{n}_o4#{h}#{sfx}, output=#{n}#{sfx})"
                   end
        end
        place(lines, var, n, "#{n}#{sfx}", batch, sfx)
      end

      # s^2 depthwise phase convs, each written to (s*i + ry, s*j + rx); each phase's 3x3 kernel has one nonzero 2x2
      # window at (oy, ox): a 2x2 conv on the padded input's (H + 1) x (W + 1) view at (oy, ox)
      def rsup(op, batch, lines, var, sfx)
        ir = @ir
        a = op.a
        n = op.name
        sbuf = plain(var, op.srcs[0])
        ti = ir.t[op.srcs[0]]
        d, doff = dst(lines, var, n, batch, sfx)
        st = a["s"]
        c = ir.t[n].c
        icr = ti.w > 3 ? @dw_icr : 1
        views = {}
        st.times do |ry|
          st.times do |rx|
            k3 = a["w"].data[(ry * st + rx) * 9, 9]
            oy = k3[0, 3].any? { |v| v != 0 } ? 0 : 1
            ox = [k3[0], k3[3], k3[6]].any? { |v| v != 0 } ? 0 : 1
            k2 = [k3[oy * 3 + ox], k3[oy * 3 + ox + 1], k3[(oy + 1) * 3 + ox], k3[(oy + 1) * 3 + ox + 1]]
            raise Error, "#{n}: phase kernel outside its 2x2 window" unless k2.sum == k3.sum
            unless views.key?([oy, ox])
              vy = "#{n}_v#{oy}#{ox}#{sfx}"
              lines << "        #{vy}h = axol.atomic.slice(#{sbuf}, dim=1, start=#{oy}, end=#{oy + ti.h - 1})"
              lines << "        #{vy} = axol.atomic.slice(#{vy}h, dim=2, start=#{ox}, end=#{ox + ti.w - 1})"
              views[[oy, ox]] = vy
            end
            w4 = ND.new("int8", [c, 1, 2, 2], k2 * c)
            Pack.group_ops(w4, c).each do |o0, w_op, i0, nib|
              tag = "#{n}_#{ry}#{rx}_#{o0}"
              const("W_#{tag}") { Pack.weight(w_op, icr, 1) }
              @ns["M_#{tag}"] = ND.full("float32", [64], a["m"])
              lines << "        fused_conv.slot_conv(#{views[[oy, ox]]}, W_#{tag}, (2, 2), (1, 1), (0, 0), [cdc.mul(M_#{tag})], #{icr}, #{d}, " \
                       "#{doff + o0}, dw=1, in_offset=#{i0}, in_blocks=#{nib}, out_stride=#{st}, out_py=#{ry}, out_px=#{rx})"
            end
          end
        end
      end

      # a binary op's IFD1 operand must be float: cast an int8 one to float16 (exact)
      def float_rhs(lines, var, t, batch, sfx)
        buf = plain(var, t)
        return buf if @ir.t[t].dtype != "int8"
        alloc(lines, "#{t}_h#{sfx}", @ir.t[t], batch, nil, "float16")
        lines << "        axol.atomic.dpu_cast(#{buf}, output=#{t}_h#{sfx})"
        "#{t}_h#{sfx}"
      end

      # [mul m] [add b] [relu] [min clip_hi] [lut]
      def chain(op, tag = nil)
        a = op.a
        t = tag || op.name
        steps = ["cdc.mul(M_#{t})"]
        steps << "cdc.add(B_#{t})" unless a["b"].nil?
        steps << "cdc.relu()" if Lower.truthy(a["relu"])
        steps << "cdc.minimum(#{MetisGen.py_repr(a["clip_hi"])})" unless a["clip_hi"].nil?
        unless a["lut"].nil?
          @ns["L_#{op.name}"] = a["lut"].table
          steps << "cdc.lut(L_#{op.name})"
        end
        unless a["post"].nil? # M_<tag> is m[c0 * 64:][:len]: tags are <op>, <op>_<block> or <op>_<dy><dx>
          mt = @ns["M_#{t}"]
          post = a["post"].data
          c0 = t == op.name || mt.size == post.size ? 0 : Integer(t[(op.name.size + 1)..], 10) * 64
          raise Error, "#{t}: post slice" unless c0 + mt.size <= post.size
          @ns["P_#{t}"] = ND.new("float32", [mt.size], post[c0, mt.size])
          steps << "cdc.mul(P_#{t})"
        end
        "[#{steps.join(", ")}]"
      end

      # a[k][o0:o1] (numpy slicing: clipped to the array; ICR-packed weights have icr x the output blocks)
      def mslice(a, k, o0, o1)
        return nil if a[k].nil?
        v = a[k].data[o0...o1] || []
        ND.new("float32", [v.size], v)
      end

      def conv(op, batch, lines, var, sfx)
        ir = @ir
        a = op.a
        n = op.name
        sbuf, soff, total = var[op.srcs[0]]
        k = a["w"].shape[2]
        s = a["stride"]
        p = a["pad"]
        @ns["M_#{n}"] = a["m"]
        @ns["B_#{n}"] = a["b"]
        if Lower.dw?(op) # depthwise / grouped: per op a fixed range of input blocks
          sbuf = plain(var, op.srcs[0])
          d, doff = dst(lines, var, n, batch, sfx)
          icr = ir.t[n].w > 1 && s <= 2 ? @dw_icr : 1
          gops = cached("_gops_#{n}") { a.fetch("blockdiag", false) ? Pack.sparse_ops(a["w"]) : Pack.group_ops(a["w"], a["groups"]) }
          gops.each do |o0, w_op, i0, nib|
            tag = "#{n}_#{o0}"
            ob = w_op.shape[0] / 64
            const("W_#{tag}") { Pack.weight(w_op, icr, s) }
            @ns["M_#{tag}"] = mslice(a, "m", o0 * 64, (o0 + ob) * 64)
            @ns["B_#{tag}"] = mslice(a, "b", o0 * 64, (o0 + ob) * 64) unless a["b"].nil?
            lines << "        fused_conv.slot_conv(#{sbuf}, W_#{tag}, (#{k}, #{k}), (#{s}, #{s}), (#{p}, #{p}), #{chain(op, tag)}, #{icr}, #{d}, " \
                     "#{doff + o0}, dw=1, pad_val=#{a["pad_val"]}, in_offset=#{i0}, in_blocks=#{nib})"
          end
          return
        end
        w = -> { Pack.widen(a["w"], soff, total) } # the homes (soff, total) do not depend on the batching
        d, doff = dst(lines, var, n, batch, sfx)
        if a["rows"] && k == 1 && s == 1
          raise Error, "#{n}: MVM bias on a 1-block input" unless total >= 2
          const("W_#{n}") { Pack.p1x1_bias(w.call, a["rows"]) }
          lines << "        fused_conv.conv1x1_bias(#{sbuf}, W_#{n}, #{chain(op)}, #{d}, #{doff})"
        elsif a["rows"] && k == 1
          wp = cached("_wp_#{n}") { Pack.append_bias(Pack.weight(w.call, 1, s), a["rows"]) }
          per = [1, @chunk / wp.shape[1..].reduce(:*)].max # <= 1 MiB per chunk (L1 staging)
          (0...wp.shape[0]).step(per) do |c0|
            c1 = [c0 + per, wp.shape[0]].min
            @ns["W_#{n}_#{c0}"] = wp.rows(c0, c1)
            @ns["M_#{n}_#{c0}"] = mslice(a, "m", c0 * 64, c1 * 64)
            lines << "        fused_conv.slot_conv(#{sbuf}, W_#{n}_#{c0}, (1, 1), (#{s}, #{s}), (0, 0), #{chain(op, "#{n}_#{c0}")}, 1, #{d}, #{doff + c0}, 1)"
          end
        else
          icr = k == 3 && s == 1 && ir.t[n].h >= 56 ? 2 : 1
          wp = cached("_wp_#{n}") { Pack.weight(w.call, icr, s) }
          lim = s > 1 ? @chunk : @chunk_s1
          per = icr > 1 || wp.size <= lim ? wp.shape[0] : [1, @chunk / wp.shape[1..].reduce(:*)].max
          (0...wp.shape[0]).step(per) do |c0| # big weights in <= CHUNK output-block chunks (L1 staging)
            c1 = [c0 + per, wp.shape[0]].min
            tag = per >= wp.shape[0] ? n : "#{n}_#{c0}"
            @ns["W_#{tag}"] = wp.rows(c0, c1)
            @ns["M_#{tag}"] = mslice(a, "m", c0 * 64, c1 * 64)
            @ns["B_#{tag}"] = mslice(a, "b", c0 * 64, c1 * 64) unless a["b"].nil?
            lines << "        fused_conv.slot_conv(#{sbuf}, W_#{tag}, (#{k}, #{k}), (#{s}, #{s}), (#{p}, #{p}), #{chain(op, tag)}, #{icr}, #{d}, " \
                     "#{doff + c0}, 0, 0, #{a["pad_val"]})"
          end
        end
      end

      # ---------------------------------------------------------------------------------------------- program
      def source(bb, half)
        ir = @ir
        @allocated = {}
        segs = segments(bb, half)
        @segs = segs
        x = ir.ops[0].name
        tx = ir.t[x]
        xs = [tx.h, tx.w, tx.c / 64]
        if ir.ops[0].a["layout"] == "stem"
          a = ir.ops[0].a
          xs = [a["rows"], a["cols"] / 16, 1]
        end
        @xs = xs
        lines = ["@A.ir_module", "class Net:", "    @A.prim_func",
                 %(    def main(x: A.Buffer((#{bb}, #{xs[0]}, #{xs[1]}, #{xs[2]}), "int8x64", scope=A.DDR)):)]
        ir.outputs.each_with_index do |name, k|
          to = ir.t[name]
          lines << %(        out#{k} = A.alloc_buffer((#{bb}, #{to.h}, #{to.w}, #{to.c / 64}), "#{DT[to.dtype]}", scope=A.DDR))
        end
        run_seg = lambda do |i, base|
          ops, batch = segs[i]
          sfx = "_s#{i}_#{base}"
          var = {}
          if i.zero?
            lines << %(        x#{sfx} = A.alloc_buffer((#{batch}, #{xs[0]}, #{xs[1]}, #{xs[2]}), "int8x64", scope=A.L1))
            lines << "        axol.atomic.copy(x[#{base}:#{base + batch}, 0:#{xs[0]}, 0:#{xs[1]}, 0:#{xs[2]}], output=x#{sfx})"
            var[x] = ["x#{sfx}", 0, xs[2]]
          else
            prev_ops, pb = segs[i - 1]
            t = prev_ops[-1].name
            ti = ir.t[t]
            key, off, total = @homes.fetch(t, [nil, 0, ti.c / 64])
            mid = "mid#{sfx}"
            lines << %(        #{mid} = A.alloc_buffer((#{batch}, #{ti.h}, #{ti.w}, #{total}), "int8x64", scope=A.L2))
            (batch / pb).times do |g|
              v = run_seg.call(i - 1, base + g * pb)
              lines << "        axol.atomic.strided_write(#{mid}, #{v}, offset=#{g * pb}, dim=0)"
            end
            l1 = key ? "#{key}#{sfx}" : "#{mid}_l1" # a home buffer keeps its name: later ops write into it
            alloc(lines, l1, ti, batch, total)
            @allocated[l1] = true if key
            lines << "        axol.atomic.copy(#{mid}, output=#{l1})"
            var[t] = [l1, off, total]
          end
          emit(ops, batch, lines, var, sfx, base, bb)
          next nil if i == segs.size - 1
          last = ops[-1].name
          @homes.key?(last) ? var[last][0] : plain(var, last)
        end
        ok = (bb % segs[-1][1]).zero? && (0...(segs.size - 1)).all? { |j| (segs[j + 1][1] % segs[j][1]).zero? }
        raise Error, "segment batches #{segs.map { |s| s[1] }}" unless ok
        (0...bb).step(segs[-1][1]) { |base| run_seg.call(segs.size - 1, base) }
        lines << "        A.output(#{(0...ir.outputs.size).map { |k| "out#{k}" }.join(", ")})"
        "#{lines.join("\n")}\n"
      end

      # the program's constants as a blob (null for an absent bias)
      def save_consts(dir, name = "consts")
        b = Blob.new
        consts = @ns.to_h { |k, v| [k, v.nil? ? nil : b.put(k, v)] }
        b.write(dir, name, { "consts" => consts, "segments" => @segs.map { |ops, bt| [ops[0].name, ops[-1].name, bt] } })
      end
    end
  end
end
