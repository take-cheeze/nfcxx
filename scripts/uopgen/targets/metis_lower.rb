# frozen_string_literal: true
# Metis lowering: a traced int8 CNN graph (the mtg frontend's graph.json, see docs/notes/uop-metis-gen.md) -> the
# Metis-native IR, the same network rewritten into the forms the hand-written ResNet-50 found fast on the Metis.
# A port of mtg/lower.py; the outputs (IR, notes) compare exactly with it. Each rewrite is a pattern, applied
# wherever it fits:
#
# * channel layout: every stored tensor has a multiple of 64 channels (one PWORD per pixel block), padded channels
#   are 0; a concat lays its parts out block-aligned, so a tensor's real channels sit at `cmap` (stored indices).
# * stem: a first conv on <= 4 input channels, k <= 7, stride 2 runs as a swICR conv on an "unpacked" input
#   (16 pixels x 4 channels per PWORD). With relu and a single 3x3/s2/p1 maxpool reader, channel 3 is a border
#   indicator: one extra row/column driven to -128, which is the maxpool's padding.
# * fused residual: add(identity, conv1x1(s)) with the conv's m = 1/K becomes one conv over z = [s | identity]
#   whose IMC also holds diag(K) (h*w >= fuse_min_hw, other readers of s / identity are 1x1 convs; refused when
#   m is not 1/K within res_snap_tol).
# * offset storage: a uint8 tensor (after a relu) is stored as v - 128 when every consumer can take it; the int8
#   clip at -128 is then the relu.
# * stem bias: the indicator channel is c0 off the border and its free kernel taps carry the stem bias.
# * MVM bias: a 1x1 conv adds its bias as one extra reduction row of constant -128 whose weights sum to
#   R = rint(-b / (m * 128)), so its DPU chain is a single mul.
require_relative "metis_nd"

module UopGen
  module MetisGen
    GNode = Struct.new(:kind, :name, :srcs, :shape, :dtype, :layer)

    # graph.json (+ graph.bin) as written by mtg/export_rb.py
    Graph = Struct.new(:nodes, :outputs) do
      def self.load(dir)
        r = BlobReader.new(dir, "graph")
        raise Error, "graph version #{r.doc["version"].inspect}" unless r.doc["version"] == 1
        nodes = r.doc["nodes"].map do |n|
          GNode.new(n["kind"], n["name"], n["srcs"], n["shape"], n["dtype"], r.decode(n["layer"]))
        end
        new(nodes, r.doc["outputs"])
      end

      def node(name) = nodes.find { |n| n.name == name }
    end

    TInfo = Struct.new(:c, :creal, :h, :w, :dtype, :off, :u8, :cmap)
    MOp = Struct.new(:kind, :name, :srcs, :a)

    class MIR
      attr_accessor :ops, :t, :outputs, :padneg, :notes

      def initialize(ops, t, outputs)
        @ops, @t, @outputs, @padneg, @notes = ops, t, outputs, false, []
      end

      def output = @outputs[0]

      def producer(name) = @ops.find { |o| o.name == name }

      def consumers(name) = @ops.select { |o| o.srcs.include?(name) }

      def save(dir, name = "mir")
        b = Blob.new
        ops = @ops.map { |op| { "kind" => op.kind, "name" => op.name, "srcs" => op.srcs, "a" => b.enc("op.#{op.name}", op.a) } }
        t = @t.to_h do |k, v|
          [k, { "c" => v.c, "creal" => v.creal, "h" => v.h, "w" => v.w, "dtype" => v.dtype, "off" => v.off, "u8" => v.u8,
                "cmap" => b.put("t.#{k}.cmap", ND.new("int64", [v.cmap.size], v.cmap)) }]
        end
        b.write(dir, name, { "ops" => ops, "t" => t, "outputs" => @outputs, "padneg" => @padneg, "notes" => @notes })
      end
    end

    module Lower
      DEFAULTS = { "stem" => true, "stem_bias" => true, "stem_c0" => 32, "fuse_res" => true, "fuse_min_hw" => 28 * 28,
                   "res_kmax" => 127, "res_snap_tol" => 0.01, "offsets" => true, "fold_max" => 2048.0, "mvm_bias" => true,
                   "mvm_bias_err" => 1.0, "mvm_bias_real" => true, "f16_branch" => false }.freeze

      module_function

      # "mvm_bias=0,mvm_bias_err=0.5" (mtg's LOWER env) -> options
      def parse_opts(s)
        s.to_s.split(",").reject(&:empty?).to_h do |kv|
          k, v = kv.split("=", 2)
          [k, v.match?(/\A-?\d+\z/) ? Integer(v, 10) : Float(v)]
        end
      end

      def truthy(v) = !(v.nil? || v == false || v == 0)

      def lower(g, opts = {})
        o = DEFAULTS.merge(opts)
        ir = build(g)
        stem(ir) if truthy(o["stem"])
        fuse_residual(ir, o["fuse_min_hw"], o["res_kmax"], o["res_snap_tol"]) if truthy(o["fuse_res"])
        offsets(ir, o["fold_max"].to_f) if truthy(o["offsets"])
        stem_bias(ir, o["stem_c0"], o["mvm_bias_err"]) if truthy(o["stem"]) && truthy(o["stem_bias"])
        mvm_bias(ir, o["mvm_bias_err"], truthy(o["mvm_bias_real"])) if truthy(o["mvm_bias"])
        f16_branches(ir) if truthy(o["f16_branch"])
        f16_branches(ir, "qadd", quiet: true)
        f16_branches(ir, "qmul", quiet: true)
        outputs_early(ir)
        ir.ops.each do |op|
          if op.kind == "conv" && op.a["stem"] && op.a["stem"]["border"]
            raise Error, "stem border needs an offset-stored stem output" unless ir.t[op.name].off
          end
          raise Error, "#{op.name}: an add with relu whose output cannot be offset-stored" if %w[add qadd].include?(op.kind) && truthy(op.a["relu"])
        end
        ir
      end

      def dw?(op) = op.kind == "conv" && (op.a["groups"] > 1 || op.a.fetch("blockdiag", false))

      def is_1x1(op)
        %w[conv convres].include?(op.kind) && !op.a["stem"] && !dw?(op) && op.a["w"].shape[2..] == [1, 1]
      end

      def no_act(op) = !op.a["relu"] && op.a["clip_hi"].nil? && op.a["lut"].nil? && op.a["post"].nil?

      def identity_map?(t) = t.cmap == (0...t.creal).to_a

      # ---------------------------------------------------------------------------------------------- arrays
      def f32nd(vals) = ND.new("float32", [vals.size], vals.map { |v| MetisGen.f32(v) })

      # dst[rmap[o], cmap[i]] = src[o, i] for (Co, Ci, kh, kw) weights
      def place_w(dst, src, rmap, cmap)
        co, ci = src.shape[0, 2]
        kk = src.size / [co * ci, 1].max
        dci = dst.shape[1]
        co.times do |o|
          ci.times do |i|
            dst.data[(rmap[o] * dci + cmap[i]) * kk, kk] = src.data[(o * ci + i) * kk, kk]
          end
        end
        dst
      end

      # the layer's per-channel post-activation multiplier laid out like m (m[pos] = post; 1 elsewhere): {"post" => ...}
      # for the attributes of a conv made from a layer, {} when the layer has none
      def lay_post(lay, m, pos)
        return { "post" => nil } if lay["post"].nil?
        out = ND.full("float32", m.shape, 1.0)
        pos.each_with_index { |r, j| out.data[r] = lay["post"].data[j] }
        { "post" => out }
      end

      def conv_attrs(w, groups, stride, pad, m, b, relu, clip_hi, lut, out, extra = {})
        { "w" => w, "groups" => groups }.merge(extra).merge(
          "stride" => stride, "pad" => pad, "pad_val" => 0, "m" => m, "b" => b, "rows" => nil, "relu" => relu,
          "clip_hi" => clip_hi, "lut" => lut, "out" => out, "stem" => nil
        )
      end

      # ---------------------------------------------------------------------------------------------- build
      def build(g)
        t = {}
        ops = []
        g.nodes.each do |n|
          c, h, w = n.shape
          dt = n.dtype == "uint8" ? "int8" : n.dtype
          if n.kind == "input"
            t[n.name] = TInfo.new(MetisGen.ceil64(c), c, h, w, "int8", false, false, (0...c).to_a)
            ops << MOp.new("input", n.name, [], { "layout" => "plain" })
            next
          end
          lay = n.layer
          u8 = n.dtype == "uint8"
          case n.kind
          when "convT"
            raise Error, "#{n.name}: m/b not set (calibrate?)" if lay["m"].nil? || lay["b"].nil?
            src = t[n.srcs[0]]
            co, _ci, k, = lay["w"].shape
            c64 = MetisGen.ceil64(co)
            wt = place_w(ND.zeros("int8", [c64, src.c, k, k]), lay["w"], (0...co).to_a, src.cmap)
            m = ND.full("float32", [c64], 1.0)
            co.times { |i| m.data[i] = lay["m"].data[i] }
            s_, p_, op_ = lay["stride"], lay["padding"], lay["output_padding"]
            if k == s_ && p_.zero? && op_.zero? # k^2 phase convs
              t[n.name] = TInfo.new(c64, c, h, w, dt, false, u8, (0...co).to_a)
              b = ND.zeros("float32", [c64, k, k])
              co.times { |i| (k * k).times { |j| b.data[i * k * k + j] = lay["b"].data[i] } }
              ops << MOp.new("convT", n.name, n.srcs.dup, conv_attrs(wt, 1, k, 0, m, b, lay["relu"], lay["clip_hi"], lay["lut"], lay["out"],
                                                                    lay_post(lay, m, (0...co).to_a)))
              next
            end
            lo = k - 1 - p_
            raise Error, "#{n.name}: padding > kernel - 1" if lo.negative?
            hd = (src.h - 1) * s_ + 1 + 2 * lo + op_
            wd = (src.w - 1) * s_ + 1 + 2 * lo + op_
            dn = "#{n.name}_z"
            t[dn] = TInfo.new(src.c, src.creal, hd, wd, src.dtype, false, src.u8, src.cmap.dup)
            ops << MOp.new("dilate", dn, n.srcs.dup, { "s" => s_, "lo" => lo, "hi" => lo + op_, "fill" => 0 })
            t[n.name] = TInfo.new(c64, c, h, w, dt, false, u8, (0...co).to_a)
            b = ND.zeros("float32", [c64])
            co.times { |i| b.data[i] = lay["b"].data[i] }
            ops << MOp.new("conv", n.name, [dn], conv_attrs(flip(wt), 1, 1, 0, m, b, lay["relu"], lay["clip_hi"], lay["lut"], lay["out"],
                                                            lay_post(lay, m, (0...co).to_a)))
          when "conv"
            raise Error, "#{n.name}: m/b not set (calibrate?)" if lay["m"].nil? || lay["b"].nil?
            src = t[n.srcs[0]]
            co, ci, kh, kw = lay["w"].shape
            groups = lay["groups"]
            if groups > 1 && !(groups == co && ci == 1) # grouped: dense, zero outside the groups
              gi = ci
              go = co / groups
              raise Error, "#{n.name}: grouped conv on a remapped input" unless identity_map?(src)
              c64 = MetisGen.ceil64(co)
              t[n.name] = TInfo.new(c64, c, h, w, dt, false, u8, (0...co).to_a)
              wd = ND.zeros("int8", [c64, src.c, kh, kw])
              groups.times do |gr|
                place_w(wd, lay["w"].rows(gr * go, (gr + 1) * go), (gr * go...(gr + 1) * go).to_a, (gr * gi...(gr + 1) * gi).to_a)
              end
              m = ND.full("float32", [c64], 1.0)
              b = ND.zeros("float32", [c64])
              co.times { |i| m.data[i], b.data[i] = lay["m"].data[i], lay["b"].data[i] }
              ops << MOp.new("conv", n.name, n.srcs.dup,
                             conv_attrs(wd, 1, lay["stride"], lay["padding"], m, b, lay["relu"], lay["clip_hi"], lay["lut"], lay["out"],
                                        { "blockdiag" => true }.merge(lay_post(lay, m, (0...co).to_a))))
              next
            end
            if groups > 1 # depthwise: output channels follow the input's layout
              t[n.name] = TInfo.new(src.c, c, h, w, dt, false, u8, src.cmap.dup)
              wq = ND.zeros("int8", [src.c, 1, kh, kw])
              kk = kh * kw
              src.cmap.each_with_index { |r, j| wq.data[r * kk, kk] = lay["w"].data[j * kk, kk] }
              cmap_out = src.cmap
            else
              c64 = MetisGen.ceil64(co)
              t[n.name] = TInfo.new(c64, c, h, w, dt, false, u8, (0...co).to_a)
              wq = place_w(ND.zeros("int8", [c64, src.c, kh, kw]), lay["w"], (0...co).to_a, src.cmap)
              cmap_out = (0...co).to_a
            end
            cs = t[n.name].c
            m = ND.full("float32", [cs], 1.0)
            b = ND.zeros("float32", [cs])
            cmap_out.each_with_index { |r, j| m.data[r], b.data[r] = lay["m"].data[j], lay["b"].data[j] }
            ops << MOp.new("conv", n.name, n.srcs.dup,
                           conv_attrs(wq, groups > 1 ? cs : 1, lay["stride"], lay["padding"], m, b, lay["relu"], lay["clip_hi"],
                                      lay["lut"], lay["out"], lay_post(lay, m, cmap_out)))
            ops.last.a["pad_val"] = lay["pad_val"] if lay["pad_val"]
          when "concat"
            parts = n.srcs.map { |s| t[s] }
            offs = parts.each_with_object([0]) { |p, acc| acc << acc[-1] + p.c }
            cmap = parts.each_with_index.flat_map { |p, i| p.cmap.map { |v| v + offs[i] } }
            t[n.name] = TInfo.new(offs[-1], c, h, w, dt, false, u8, cmap)
            ops << MOp.new("concat", n.name, n.srcs.dup, { "offs" => offs[0...-1].map { |o| o / 64 } })
          else
            build_other(n, t, ops, c, h, w, dt, u8)
          end
        end
        MIR.new(ops, t, g.outputs.dup)
      end

      def flip(w)
        co, ci, kh, kw = w.shape
        out = ND.zeros("int8", w.shape)
        co.times do |o|
          ci.times do |i|
            base = (o * ci + i) * kh * kw
            kh.times { |y| kw.times { |x| out.data[base + y * kw + x] = w.data[base + (kh - 1 - y) * kw + (kw - 1 - x)] } }
          end
        end
        out
      end

      def ones_dw(c, kh, kw) = ND.full("int8", [c, 1, kh, kw], 1)

      def build_other(n, t, ops, c, h, w, dt, u8)
        lay = n.layer
        src = t[n.srcs[0]]
        case n.kind
        when "add"
          other = t[n.srcs[1]]
          unless src.cmap == other.cmap && src.c == other.c
            relayout_for(n, t, ops)
            src, other = t[n.srcs[0]], t[n.srcs[1]]
          end
          raise Error, "#{n.name}: operand layouts differ" unless src.cmap == other.cmap && src.c == other.c
          t[n.name] = TInfo.new(src.c, c, h, w, dt, false, u8, src.cmap.dup)
          ops << if (k = lay["scales"]) # a ka + b kb: operands on other scales than the result
                   MOp.new("qadd", n.name, n.srcs.dup, { "relu" => lay["relu"], "ka" => k[0], "kb" => k[1], "c" => 0.0 })
                 else
                   MOp.new("add", n.name, n.srcs.dup, { "relu" => lay["relu"] })
                 end
        when "maxpool", "upsample"
          t[n.name] = TInfo.new(src.c, c, h, w, dt, false, u8, src.cmap.dup)
          a = n.kind == "maxpool" ? { "k" => lay["k"], "s" => lay["s"], "p" => lay["p"] } : { "scale" => lay["scale"] }
          ops << MOp.new(n.kind, n.name, n.srcs.dup, a)
        when "gap"
          if lay["out"] == "int8" # a depthwise conv over the whole map, scale / area
            k = gap_pre_k(src.h, src.w)
            src_name = n.srcs[0]
            if k > 1 # AvgPool2d(k) first
              pn = "#{n.name}_pre"
              t[pn] = TInfo.new(src.c, src.creal, src.h / k, src.w / k, src.dtype, false, src.u8, src.cmap.dup)
              ops << MOp.new("conv", pn, [src_name],
                             conv_attrs(ones_dw(src.c, k, k), src.c, k, 0, ND.full("float32", [src.c], MetisGen.f32(1.0 / (k * k))),
                                        ND.zeros("float32", [src.c]), src.u8, nil, nil, "int8"))
              src_name = pn
              src = t[pn]
            end
            t[n.name] = TInfo.new(src.c, c, h, w, dt, false, false, src.cmap.dup)
            area = src.h * src.w
            ops << MOp.new("conv", n.name, [src_name],
                           conv_attrs(ones_dw(src.c, src.h, src.w), src.c, 1, 0,
                                      ND.full("float32", [src.c], MetisGen.f32(lay["scale"].to_f / area)),
                                      ND.zeros("float32", [src.c]), false, nil, nil, "int8"))
          else
            t[n.name] = TInfo.new(src.c, c, h, w, dt, false, false, src.cmap.dup)
            ops << MOp.new("gap", n.name, n.srcs.dup, { "area" => src.h * src.w, "out" => lay["out"], "scale" => lay["scale"], "in_off" => false })
          end
        when "slice" # an alias: the source's storage, a subset of its channels
          t[n.name] = TInfo.new(src.c, c, h, w, dt, false, u8, src.cmap[lay["start"]...lay["end"]])
          ops << MOp.new("slice", n.name, n.srcs.dup, {})
        when "avgpool" # a depthwise conv with weights 1 and scale 1 / k^2
          t[n.name] = TInfo.new(src.c, c, h, w, dt, false, u8, src.cmap.dup)
          k = lay["k"]
          ops << MOp.new("conv", n.name, n.srcs.dup,
                         conv_attrs(ones_dw(src.c, k, k), src.c, lay["s"], lay["p"], ND.full("float32", [src.c], MetisGen.f32(1.0 / (k * k))),
                                    ND.zeros("float32", [src.c]), u8, nil, nil, "int8"))
        when "resize"
          plan = resize_plan([src.h, src.w], lay["out_hw"], lay["align"])
          t[n.name] = TInfo.new(src.c, c, h, w, dt, false, false, src.cmap.dup)
          if plan && plan[0] == "down"
            wt, m = resize_phase_weights(*plan)
            ops << MOp.new("conv", n.name, n.srcs.dup,
                           conv_attrs(ND.new("int8", [src.c] + wt.shape[1..], wt.data * src.c), src.c, plan[1], 0,
                                      ND.full("float32", [src.c], m), ND.zeros("float32", [src.c]), false, nil, nil, "int8"))
          elsif plan
            ep = "#{n.name}_ep"
            t[ep] = TInfo.new(src.c, c, src.h + 2, src.w + 2, dt, false, false, src.cmap.dup)
            ops << MOp.new("edgepad", ep, n.srcs.dup, {})
            wt, m = resize_phase_weights(*plan)
            ops << MOp.new("rsup", n.name, [ep], { "s" => plan[1], "w" => wt, "m" => m })
          else
            ops << MOp.new("resize", n.name, n.srcs.dup, { "out_hw" => lay["out_hw"], "align" => lay["align"] })
          end
        when "mul"
          gt = t[n.srcs[1]]
          raise Error, "#{n.name}: operand layouts differ" unless src.cmap == gt.cmap && src.c == gt.c
          t[n.name] = TInfo.new(src.c, c, h, w, dt, false, false, src.cmap.dup)
          ops << MOp.new("mul", n.name, n.srcs.dup, { "scale" => lay["scale"], "bcast" => gt.h == 1 && src.h > 1 })
          if (z = lay["zeros"]) # (a - za) (b - zb) scale + zo
            ops.last.kind = "qmul"
            ops.last.a.update("za" => z[0], "zb" => z[1], "zo" => z[2])
          end
        when "attn" # the SDK's fused SDPA kernel, per head
          n.srcs.each do |s_|
            ts = t[s_]
            raise Error, "#{n.name}: #{s_} is padded" unless ts.c == ts.creal && identity_map?(ts)
          end
          t[n.name] = TInfo.new(c, c, h, w, "int8", false, false, (0...c).to_a)
          ops << MOp.new("attn", n.name, n.srcs.dup, { "heads" => lay["heads"], "scale" => lay["scale"], "out_scale" => lay["out_scale"],
                                                       "exp_l" => lay["exp_l"], "_inv_l" => lay["inv_l"] })
        else
          raise Error, "unknown node kind #{n.kind}"
        end
      end

      GAP_MAX_AREA = 256

      # nn.GlobalAvgPool.pre_k: int8 GAP on a map larger than 256 pixels averages k x k first
      def gap_pre_k(h, w)
        return 1 if h * w <= GAP_MAX_AREA
        (2..h).find { |k| (h % k).zero? && (w % k).zero? && (h / k) * (w / k) <= GAP_MAX_AREA }
      end

      # nn.resize_plan: ["up", s] / ["down", s] for an integer factor 2..4 on both axes, align_corners false
      def resize_plan(in_hw, out_hw, align)
        h, w = in_hw
        oh, ow = out_hw
        return nil if align || ENV.fetch("RESIZE_FAST", "1") == "0"
        return ["up", oh / h] if (oh % h).zero? && (ow % w).zero? && oh / h == ow / w && (2..4).cover?(oh / h)
        return ["down", h / oh] if (h % oh).zero? && (w % ow).zero? && h / oh == w / ow && (2..4).cover?(h / oh)
        nil
      end

      # nn.resize_matrix_int8, the SDK's blend for any ratio: per output index { input index => weight of 127 }
      def resize_matrix(n, m, align)
        Array.new(m) do |i|
          at = if align then m > 1 ? i * (n - 1) / (m - 1).to_f : 0.0
               else [(i + 0.5) * n / m - 0.5, 0.0].max
               end
          k = at.floor
          w = Hash.new(0.0)
          w[k] += 1.0 - (at - k)
          w[[k + 1, n - 1].min] += at - k
          w.transform_values { |v| MetisGen.rint(v * 127.0).clamp(-127, 127) }.reject { |_, v| v.zero? }
        end
      end

      def taps(off, s)
        k = off.floor
        f = ((off - k) * 2 * s).round(half: :even)
        [k, [2 * s - f, f]]
      end

      # nn.resize_phase_weights -> [int8 weights, float32 m]
      def resize_phase_weights(kind, s)
        if kind == "up"
          w1 = Array.new(s) { Array.new(3, 0) }
          s.times do |r|
            k, (a, b) = taps((r + 0.5) / s - 0.5, s)
            w1[r][k + 1] = a
            w1[r][k + 2] = b
          end
          data = []
          s.times { |ry| s.times { |rx| 3.times { |y| 3.times { |x| data << w1[ry][y] * w1[rx][x] } } } }
          w = ND.new("int8", [s, s, 3, 3], data)
        else
          k, (a, b) = taps((s - 1) / 2.0, s)
          w1 = Array.new(k + 2, 0)
          w1[k] = a
          w1[k + 1] = b
          w = ND.new("int8", [1, 1, k + 2, k + 2], w1.flat_map { |p| w1.map { |q| p * q } })
        end
        raise Error, "resize weight > 127" if w.max > 127
        [w, MetisGen.f32(1.0 / (2 * s)**2)]
      end

      # the add's operands are stored in different channel layouts: give a conv operand that only feeds this add the
      # other operand's layout (its weight rows, m and b move with it)
      def relayout_for(n, t, ops)
        [1, 0].each do |i|
          conv = ops.find { |o| o.name == n.srcs[i] }
          next if conv.nil? || conv.kind != "conv" || dw?(conv) || !conv.a["stem"].nil?
          next if ops.any? { |o| o.srcs.include?(n.srcs[i]) } # an earlier op already reads it
          tgt = t[n.srcs[1 - i]]
          cur = t[n.srcs[i]]
          a = conv.a
          rest = a["w"].shape[1..]
          rl = rest.reduce(1, :*)
          w = ND.zeros("int8", [tgt.c] + rest)
          m = ND.full("float32", [tgt.c], 1.0)
          b = ND.zeros("float32", [tgt.c])
          tgt.cmap.each_with_index do |r, j|
            s = cur.cmap[j]
            w.data[r * rl, rl] = a["w"].data[s * rl, rl]
            m.data[r] = a["m"].data[s]
            b.data[r] = a["b"].data[s]
          end
          a.merge!("w" => w, "m" => m, "b" => b)
          cur.c = tgt.c
          cur.cmap = tgt.cmap.dup
          return
        end
      end

      # ---------------------------------------------------------------------------------------------- stem
      def stem(ir)
        x = ir.ops[0]
        tx = ir.t[x.name]
        cons = ir.consumers(x.name)
        return if cons.size != 1 || cons[0].kind != "conv" || tx.creal > 4
        conv = cons[0]
        co, _, kh, kw = conv.a["w"].shape
        ci = tx.creal
        if kh != kw || kh > 7 || conv.a["stride"] != 2 || co != 64 || dw?(conv)
          ir.notes << "stem: generic conv (needs k <= 7, stride 2, <= 64 output channels)"
          return
        end
        k = kh
        p = conv.a["pad"]
        ty = ir.t[conv.name]
        mp = ir.consumers(conv.name)
        border = truthy(conv.a["relu"]) && conv.a["lut"].nil? && mp.size == 1 && mp[0].kind == "maxpool" &&
                 [mp[0].a["k"], mp[0].a["s"], mp[0].a["p"]] == [3, 2, 1] && ty.h.even? && ty.w.even?
        bi = border ? 1 : 0
        oh = ty.h + bi
        ow = ty.w + bi
        off = p + 2 * bi
        rows = 2 * (oh - 1) + k
        n_j = -(-ow / 8)
        cols = (n_j + 1) * 16
        w4 = ND.zeros("int8", [co, 4, k, k])
        kk = k * k
        src = conv.a["w"]
        sci = src.shape[1]
        co.times { |o| ci.times { |i| w4.data[(o * 4 + i) * kk, kk] = src.data[(o * sci + i) * kk, kk] } }
        if border
          co.times do |o|
            base = (o * 4 + 3) * kk
            k.times { |y| k.times { |xx| w4.data[base + y * k + xx] = -127 if y < 2 || xx < 2 } }
          end
          mp[0].a["p"] = 0
        end
        conv.a.merge!("w" => w4, "pad" => 0,
                      "stem" => { "k" => k, "off" => off, "rows" => rows, "cols" => cols, "oh" => oh, "ow" => ow, "border" => border, "c0" => 0 })
        x.a.merge!("layout" => "stem", "off" => off, "rows" => rows, "cols" => cols, "border" => border, "c0" => 0)
        tx.c = 4
        ty.h = oh
        ty.w = ow
      end

      def stem_free_taps(k) = (k - 2) * (k - 2)

      # the stem's bias as weights on the constant indicator channel (value c0): steps of c0 * m output units, must fit
      # the free taps; tries c0, then 64, 96, 127
      def stem_bias(ir, c0, max_err = 0.25)
        conv = ir.ops.find { |op| op.kind == "conv" && op.a["stem"] }
        return if conv.nil? || !conv.a["stem"]["border"]
        st = conv.a["stem"]
        m = conv.a["m"].data
        b = conv.a["b"].data
        k = st["k"]
        nfree = stem_free_taps(k)
        rm = m.map { |v| MetisGen.rf18(v) }
        why = []
        [c0, 64, 96, 127].uniq.sort.each do |c|
          next if c < c0
          if c / 2.0 * rm.max > max_err
            why << "c0 #{c}: too coarse (c0 * m = #{format("%.2g", c * m.max)})"
            break
          end
          s = b.each_with_index.map { |bv, i| MetisGen.rint(bv / (rm[i] * c)).to_i }
          f = s.map { |v| v - (k * k - nfree) * -127 }
          fmax = f.map(&:abs).max
          if fmax > nfree * 127
            why << "c0 #{c}: out of range (#{fmax})"
            next
          end
          w = conv.a["w"].copy
          kk = k * k
          f.each_with_index do |fv, o|
            base = fv.div(nfree)
            rem = fv - nfree * base
            base_i = (o * 4 + 3) * kk
            (k - 2).times do |y|
              (k - 2).times do |xx|
                j = y * (k - 2) + xx
                w.data[base_i + (y + 2) * k + xx + 2] = base + (j < rem ? 1 : 0)
              end
            end
          end
          conv.a.merge!("w" => w, "b" => nil)
          st["c0"] = c
          ir.ops[0].a["c0"] = c
          ir.notes << "stem bias: indicator c0 = #{c}" if c != c0
          return
        end
        ir.notes << "stem bias: #{why.join("; ")}, kept the DPU add"
      end

      # ---------------------------------------------------------------------------------------------- fused residual
      # K per channel -> [n, parts (n, Co) int64]: n tiles of <= 127 summing to K
      def res_parts(k)
        n = (k.max / 127.0).ceil
        [n, ND.new("int64", [n, k.size], (0...n).flat_map { |i| k.map { |v| (v + i).div(n) } })]
      end

      def fuse_residual(ir, min_hw, kmax, res_snap_tol = 0.01)
        homed = {}
        ir.ops.select { |op| %w[add qadd].include?(op.kind) }.each do |add|
          ta = ir.t[add.name]
          next if ta.h * ta.w < min_hw
          cands = []
          add.srcs.each_with_index do |s, i|
            p = ir.producer(s)
            if is_1x1(p) && p.kind == "conv" && p.a["stride"] == 1 && no_act(p) && ir.consumers(s).size == 1 && identity_map?(ir.t[s])
              cands << [p.a["out"] == "float16" ? 1 : 0, ir.ops.index(p), i, p]
            end
          end
          next if cands.empty?
          _, _, i, conv = cands.max_by { |c| c[0, 2] }
          idn = add.srcs[1 - i]
          src = conv.srcs[0]
          pid = ir.producer(idn)
          next if %w[input concat slice].include?(pid.kind) || homed[idn] || homed[src] ||
                  %w[concat slice].include?(ir.producer(src).kind)
          next unless ir.consumers(idn).reject { |c| c.equal?(add) }.all? { |c| is_1x1(c) } &&
                      ir.consumers(src).reject { |c| c.equal?(conv) }.all? { |c| is_1x1(c) }
          m = conv.a["m"].data
          gain, of_id = 1.0, 1.0 # of the convolution and of the identity in the sum
          if add.kind == "qadd"
            gain, of_id = add.a.values_at(*(i.zero? ? %w[ka kb] : %w[kb ka]))
            m = m.map { |v| v * gain / of_id }
          end
          k = m.map { |v| MetisGen.rint(1.0 / v).clamp(1, kmax).to_i }
          err = m.each_with_index.map { |v, j| (1.0 / k[j] - v).abs / v }.first(ir.t[conv.name].creal).max # (the rest is padding)
          if err > res_snap_tol # would change the model: keep the separate add
            ir.notes << "#{add.name}: not fused, m is not 1/K (max rel change #{format("%.3g", err)})"
            next
          end
          ir.notes << "#{add.name}: fused residual snaps m to 1/K (max rel change #{format("%.3g", err)})" if err > 1e-3
          _n, parts = res_parts(k)
          b = gain == 1.0 ? conv.a["b"].copy : f32nd(conv.a["b"].data.map { |v| v * gain })
          a = conv_attrs(conv.a["w"], 1, 1, 0, f32nd(k.map { |v| of_id / v }), b, add.a["relu"], nil, nil, "int8", { "kparts" => parts })
          a["_id_gain"] = of_id
          ir.ops[ir.ops.index(add)] = MOp.new("convres", add.name, [src, idn], a)
          ir.ops.delete_at(ir.ops.index { |o| o.equal?(conv) })
          ir.t.delete(conv.name)
          homed[idn] = homed[src] = true
        end
      end

      # ---------------------------------------------------------------------------------------------- offsets
      # add's branch: a non-stem conv source without activation whose only consumer is the add -> [branch, identity]
      def branch_conv(ir, add)
        add.srcs.each_with_index do |s, i|
          p = ir.producer(s)
          return [s, add.srcs[1 - i]] if p.kind == "conv" && !p.a["stem"] && no_act(p) && ir.consumers(s).size == 1
        end
        nil
      end

      def wsums(w)
        co = w.shape[0]
        n = w.size / co
        Array.new(co) { |o| w.data[o * n, n].sum }
      end

      def fold(op)
        m = op.a["m"].data
        wsums(op.a["w"]).each_with_index.map { |s, o| (m[o] * 128 * s).abs }.max.to_f
      end

      def offsets(ir, fold_max = 2048.0)
        can_produce = lambda do |op, elig|
          case op.kind
          when "conv", "convres", "convT" then truthy(op.a["relu"]) && op.a["lut"].nil? && op.a["post"].nil?
          when "add" then truthy(op.a["relu"]) && !branch_conv(ir, op).nil?
          when "qadd" then truthy(op.a["relu"])
          when "maxpool", "upsample", "concat", "slice", "dilate" then op.srcs.all? { |s| elig[s] }
          else false
          end
        end
        can_consume = lambda do |op, name, elig|
          case op.kind
          # a relu add has no other way to store its output: take the fold whatever its size
          when "conv"
            !op.a["stem"] && (is_1x1(op) || fold(op) <= fold_max ||
                              (%w[add qadd].include?(ir.producer(name).kind) && truthy(ir.producer(name).a["relu"])))
          when "convres", "convT", "qadd", "qmul" then true
          when "add"
            bc = branch_conv(ir, op)
            !bc.nil? && bc[1] == name
          when "upsample", "concat", "slice", "dilate" then !!elig[op.name]
          when "gap" then op.a["out"] == "int8"
          else op.kind == "maxpool"
          end
        end
        elig = {}
        ir.ops.each { |op| elig[op.name] = true if !ir.outputs.include?(op.name) && ir.t[op.name].u8 }
        changed = true
        while changed
          changed = false
          ir.ops.each do |op|
            next unless elig[op.name]
            next if can_produce.call(op, elig) && ir.consumers(op.name).all? { |c| can_consume.call(c, op.name, elig) }
            elig.delete(op.name)
            changed = true
          end
        end
        ir.padneg = ir.ops.any? { |op| op.kind == "conv" && truthy(op.a["pad"]) && elig[op.srcs[0]] }
        elig.each_key { |name| ir.t[name].off = true }
        max_real = lambda do |n|
          p = ir.producer(n)
          if %w[conv convres].include?(p.kind) && !p.a["clip_hi"].nil?
            p.a["clip_hi"]
          elsif %w[maxpool upsample].include?(p.kind)
            max_real.call(p.srcs[0])
          elsif p.kind == "concat"
            p.srcs.map { |q| max_real.call(q) }.max
          else
            255
          end
        end
        clipped = ir.t.select { |n, ti| ti.u8 && !ti.off && max_real.call(n) > 127 }.keys
        halved = clipped.select { |n| halve(ir, n) }
        unless halved.empty?
          ir.notes << "offsets: #{halved.size} uint8 tensors stored at half scale (no offset possible): #{py_list(halved[0, 4])}"
        end
        clipped -= halved
        unless clipped.empty?
          ir.notes << "offsets: #{clipped.size} uint8 tensors stored without offset clip at 127: #{py_list(clipped[0, 4])}"
        end
        ir.ops.each do |op|
          a = op.a
          case op.kind
          when "convT"
            if ir.t[op.srcs[0]].off # per phase: sum over input channels only
              co, ci, k, = a["w"].shape
              kk = k * k
              b = a["b"].data
              m = a["m"].data
              a["b"] = ND.new("float32", a["b"].shape, Array.new(co * kk) do |j|
                o, yx = j.divmod(kk)
                s = (0...ci).sum { |i| a["w"].data[(o * ci + i) * kk + yx] }
                MetisGen.f32(b[j] + m[o] * 128 * s)
              end)
            end
            offset_out(ir, op)
          when "conv", "convres"
            if ir.t[op.srcs[0]].off
              m = a["m"].data
              fl = wsums(a["w"]).each_with_index.map { |s, o| m[o] * 128 * s }
              fmax = fl.map(&:abs).max
              if fmax > 2048 && a["w"].shape[2..] != [1, 1] # float18: 11 significant bits
                ir.notes << "#{op.name}: offset fold up to #{format("%.0f", fmax)}: float18 rounding of m*acc loses precision"
              end
              a["b"] = f32nd(a["b"].data.each_with_index.map { |v, o| v + fl[o] })
              a["pad_val"] = -128 if truthy(a["pad"])
            end
            a["b"] = f32nd(a["b"].data.map { |v| v + 128 * a["_id_gain"] }) if op.kind == "convres" && ir.t[op.srcs[1]].off
            offset_out(ir, op)
          when "gap"
            a["in_off"] = ir.t[op.srcs[0]].off
          when "dilate" # the inserted zeros are real 0
            a["fill"] = ir.t[op.name].off ? -128 : 0
          when "qmul"
            a["za"] -= 128 if ir.t[op.srcs[0]].off
            a["zb"] -= 128 if ir.t[op.srcs[1]].off
          when "qadd"
            out_off = ir.t[op.name].off
            a["c"] = 128.0 * ((ir.t[op.srcs[0]].off ? a["ka"] : 0) + (ir.t[op.srcs[1]].off ? a["kb"] : 0) - (out_off ? 1 : 0))
            a["relu"] = false if out_off
          when "add"
            out_off = ir.t[op.name].off
            bc = branch_conv(ir, op)
            if bc.nil?
              raise Error, "#{op.name}: offset operand without a branch conv" if op.srcs.any? { |s| ir.t[s].off } || out_off
              next
            end
            id_off = ir.t[bc[1]].off
            br = ir.producer(bc[0])
            d = 128 * ((id_off ? 1 : 0) - (out_off ? 1 : 0))
            br.a["b"] = f32nd(br.a["b"].data.map { |v| v + d })
            a["relu"] = false if out_off
            a["identity"] = bc[1]
            a["branch"] = bc[0]
          end
        end
      end

      def py_list(names) = "[#{names.map { |s| "'#{s}'" }.join(", ")}]"

      def scale_nd(nd, f) = ND.new("float32", nd.shape, nd.data.map { |v| MetisGen.f32(v * f) })

      # a uint8 tensor (0..255) that cannot be offset-stored: store it as v / 2 (fits int8) and double the scale of every
      # reader, instead of clipping it at 127 (one bit of it lost); false if a reader cannot take it
      def halve(ir, n)
        p = ir.producer(n)
        return false if !%w[conv convT].include?(p.kind) || !truthy(p.a["relu"]) || !p.a["lut"].nil?
        cons = ir.consumers(n)
        ok = cons.all? do |c|
          (%w[conv convT].include?(c.kind) && c.srcs[0] == n && !c.a["stem"]) || (c.kind == "mul" && c.srcs[0] == n)
        end
        return false unless ok
        a = p.a
        a["m"] = scale_nd(a["m"], 0.5)
        a["b"] = scale_nd(a["b"], 0.5)
        a["clip_hi"] = a["clip_hi"].to_f * 0.5 unless a["clip_hi"].nil?
        cons.each do |c|
          if c.kind == "mul"
            c.a["scale"] = c.a["scale"].to_f * 2
          else
            c.a["m"] = scale_nd(c.a["m"], 2)
          end
        end
        true
      end

      def offset_out(ir, op)
        return unless ir.t[op.name].off
        a = op.a
        a["b"] = ND.new("float32", a["b"].shape, a["b"].data.map { |v| MetisGen.f32(v - 128) })
        a["relu"] = false
        a["clip_hi"] = a["clip_hi"].to_f - 128 unless a["clip_hi"].nil?
      end

      # an output op nothing reads (a detection head) moves up to right after its last input
      def outputs_early(ir)
        ir.outputs.each do |name|
          op = ir.producer(name)
          next unless ir.consumers(name).empty?
          ir.ops.delete_at(ir.ops.index { |o| o.equal?(op) })
          pos = ir.ops.each_index.select { |i| op.srcs.include?(ir.ops[i].name) }.max + 1
          ir.ops.insert(pos, op)
        end
      end

      # optional: an add of two int8 tensors takes a conv operand that only feeds it as float16
      def f16_branches(ir, kind = "add", quiet: false)
        ir.ops.each do |op|
          next if op.kind != kind || op.srcs.any? { |s| ir.t[s].dtype != "int8" }
          op.srcs.reverse_each do |s|
            p = ir.producer(s)
            next unless p.kind == "conv" && !p.a["stem"] && ir.consumers(s).size == 1 && !ir.outputs.include?(s)
            next if kind != "add" && (ir.t[s].off || op.srcs.uniq.size == 1)
            next if kind == "qmul" && s != op.srcs[1]
            p.a["out"] = "float16"
            ir.t[s].dtype = "float16"
            ir.notes << "#{op.name}: branch #{s} kept as float16" unless quiet
            break
          end
        end
      end

      # ---------------------------------------------------------------------------------------------- MVM bias
      # real_only: the guard looks at the real output channels only (padding channels have m = 1 and bias 0; with
      # them a conv whose width is not a multiple of 64 never got the bias row)
      def mvm_bias(ir, max_err = 0.25, real_only = true)
        ir.ops.each do |op|
          next unless is_1x1(op)
          a = op.a
          next if a["b"].nil? || truthy(a["relu"]) || !a["lut"].nil?
          src = ir.t[op.srcs[0]]
          next if op.kind == "conv" && src.c == 64 && !ir.consumers(op.srcs[0]).all? { |c| is_1x1(c) }
          # a 1-block concat or graph input has no 2-block home (the emitter places the input itself)
          next if op.kind == "conv" && src.c == 64 && %w[concat input].include?(ir.producer(op.srcs[0]).kind)
          rm = a["m"].data.map { |v| MetisGen.rf18(v) }
          real = real_only ? ir.t[op.name].cmap : (0...rm.size).to_a
          if 64 * real.map { |i| rm[i] }.max > max_err # the bias moves in steps of 128 * m output units
            ir.notes << "#{op.name}: MVM bias too coarse (128 * m = #{format("%.2g", 128 * real.map { |i| a["m"].data[i] }.max)}), kept the DPU add"
            next
          end
          rows = a["b"].data.each_with_index.map { |v, i| MetisGen.rint(-v / (rm[i] * 128)).to_i }
          if rows.map(&:abs).max > 64 * 126
            ir.notes << "#{op.name}: MVM bias out of range, kept the DPU add"
            next
          end
          a["rows"] = ND.new("int64", [rows.size], rows)
          a["b"] = nil
        end
      end
    end
  end
end
