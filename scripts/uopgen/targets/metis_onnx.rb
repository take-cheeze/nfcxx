# frozen_string_literal: true
# A quantized ONNX CNN (QuantizeLinear / DequantizeLinear pairs, as onnxruntime's quantize_static writes them) -> the graph that
# metis_lower.rb takes, without Python. docs/notes/uop-metis-gen.md
#
# The Metis computes with symmetric scales: int8 (-127..127), or 0..255 after a relu, and the parts of a concat and a
# pool's two sides share one. ONNX gives every tensor a scale and a zero point of its own. So a Q/DQ pair is read as the
# range of its tensor's real values, the scales are chosen here (the finest that holds the ranges of all tensors that share one), and an
# activation is computed on the convolution's sums, not on quantized ones. int8 weights stay as they are wherever that is possible.
# The results are therefore close to onnxruntime's, not equal.
require_relative "../expr"
require_relative "metis_lower"
require_relative "onnx_model"

module UopGen
  module MetisOnnx
    OM = OnnxModel
    MG = MetisGen
    class Error < MG::Error; end

    # The scale of the graph's input and outputs: { name => [scale, dtype] }, real = scale * stored. An input is quantized by the host
    Import = Struct.new(:graph, :scales)

    # A constant: ints with a scale for each index of axis (axis nil: one scale), or floats (scale nil)
    Const = Struct.new(:dims, :data, :scale, :axis) do
      def floats
        return data if scale.nil?
        return data.map { |v| v * scale[0] } if scale.size == 1
        inner = dims[axis + 1..].reduce(1, :*)
        n = dims[axis]
        data.each_with_index.map { |v, i| v * scale[i / inner % n] }
      end
    end

    # kind: conv convT add mul gap avgpool maxpool upsample resize slice concat unary permute. src: values; a: attributes
    Op = Struct.new(:kind, :name, :src, :out, :a)
    # A function of one value: a tree of ../expr.rb. relu: it is max(x, 0), then clip (nil or an upper bound)
    Fn = Struct.new(:expr, :relu, :clip) do
      def call(x) = Expr.value(expr, x)
      def after(g) = Fn.new(Expr.of(expr, g.expr))
    end
    IN = [:in, 0].freeze
    def self.relu(hi = nil) = Fn.new(hi ? [:min, [:max, IN, [:const, 0.0]], [:const, hi]] : [:max, IN, [:const, 0.0]], true, hi)
    # Channels of a value on their way through Reshape / Transpose / Reshape: dims without the batch, order: the source's channel of each
    View = Struct.new(:src, :dims, :order)

    UNARY = %w[Relu Clip Sigmoid Tanh HardSwish HardSigmoid LeakyRelu Gelu Erf Exp Neg].freeze
    SHARED = %w[concat maxpool avgpool upsample resize slice].freeze # their operands and results have one scale
    FUSE_MIN_HW = MG::Lower::DEFAULTS["fuse_min_hw"]

    module_function

    def import(path) = Importer.new(OM.load(path).graph).run

    # The DPU's table for f(x * from) / to on lo..hi (in x's units): 16 straight pieces, as long as one largest error allows, that lie
    # half of it below or above the curve's extreme. Past the ends it stays what it is there: with a constant piece, or with the outer one
    # going on where that is flat or leaves int8
    def table(f, from, to, lo, hi)
      y = ->(x) { f.call(x * from) / to }
      n = 1024
      xs = Array.new(n + 1) { |i| lo + (hi - lo) * i / n }
      ys = xs.map(&y)
      piece = lambda do |i, j|
        s = (ys[j] - ys[i]) / (xs[j] - xs[i])
        e = (i..j).map { |k| ys[k] - ys[i] - s * (xs[k] - xs[i]) }
        [s, ys[i] - s * xs[i] + (e.min + e.max) / 2, (e.max - e.min) / 2]
      end
      going = ->(slope, at) { slope.abs * (hi - lo) < 0.5 || (at.abs > 126.5 && slope.positive? == at.positive?) }
      below = going.call(-(ys[8] - ys[0]) / (xs[8] - xs[0]), ys[0]) ? [] : [[0, [0.0, ys[0], 0.0]]]
      above = going.call((ys[n] - ys[n - 8]) / (xs[n] - xs[n - 8]), ys[n]) ? [] : [[n, [0.0, ys[n], 0.0]]]
      room = 16 - below.size - above.size
      cover = lambda do |tol|
        at, out = 0, []
        while at < n
          return nil if out.size == room
          a, b = at + 1, n # the furthest end within tol, by halving: an error grows with the piece, except for what does not matter here
          while a < b
            mid = (a + b + 1) / 2
            piece.call(at, mid)[2] <= tol ? a = mid : b = mid - 1
          end
          out << [a, piece.call(at, a)]
          at = a
        end
        out
      end
      least, most = 0.0, (ys.max - ys.min) + 1e-9
      best = cover.call(most)
      24.times do
        mid = (least + most) / 2
        (c = cover.call(mid)) ? (best, most = c, mid) : least = mid
      end
      best = cover.call(1e-9) || best
      best = below + best + above
      last = best.size - 1
      best += [best.last] * (15 - last)
      ends = best.each_with_index.map { |(j, _), i| i >= last ? 1e30 : xs[j] }
      vals = ends + best.map { |_, p| p[0] } + best.map { |_, p| p[1] }
      MG::LUT.new(MG::ND.new("float32", [64], vals.map { |v| MG.rf18(MG.f32(v)) } + [0.0] * 16))
    end

    class Importer
      def initialize(graph)
        @g = graph
        @const = {}
        @alias = {}
        @dims = {}  # value -> dims without the batch
        @range = {} # value -> [least, most] real value its quantization holds
        @views = {}
        @ops = []
        @notes = []
      end

      def run
        graph_inputs
        @g.nodes.each { |n| read(n) }
        @outputs = @g.outputs.map { |o| value(o.name) }
        functions
        fuse
        drop_unused
        types
        scales
        zeros
        nodes = [MG::GNode.new("input", @input, [], @dims[@input], "int8", {})] + @ops.map { |o| node(o) }
        names = nodes.each_with_index.to_h { |n, i| [n.name, i.zero? ? "x" : ident(n.name, i)] }
        nodes.each { |n| n.srcs = n.srcs.map { |s| names.fetch(s) }; n.name = names.fetch(n.name) }
        ios = [@input] + @outputs.uniq
        Import.new(MG::Graph.new(nodes, @outputs.map { |o| names.fetch(o) }), ios.to_h { |v| [names.fetch(v), [scale(v), dtype(v)]] })
      end

      private

      def fail!(node, msg) = raise(Error, "#{node.op_type} #{node.name.empty? ? node.outputs[0] : node.name}: #{msg}")

      def ident(name, i) = "n#{i}_#{name.gsub(/\W+/, "_").gsub(/\A_+|_+\z/, "")[-24..] || name.gsub(/\W+/, "_").gsub(/\A_+|_+\z/, "")}"

      # --------------------------------------------------------------------------------------------- reading
      def graph_inputs
        ins = @g.inputs.reject { |i| @g.initializers.key?(i.name) }
        raise Error, "#{ins.size} inputs: only one image input" unless ins.size == 1
        d = ins[0].dims
        raise Error, "input #{ins[0].name}#{d}: want N x C x H x W with C, H and W known" unless d && d.size == 4 && d[1..].all?(Integer)
        @input = ins[0].name
        @dims[@input] = d[1..]
      end

      def value(name)
        name = @alias[name] while @alias.key?(name)
        raise Error, "#{name}: a view of channels that nothing puts back" if @views.key?(name)
        raise Error, "#{name}: neither computed nor an input" unless @dims.key?(name)
        name
      end

      def const(name)
        return nil if name.nil? || name.empty?
        @const[name] ||= (t = @g.initializers[name]) && tensor(t)
      end

      def tensor(t)
        pack = { OM::FLOAT => "e*", OM::DOUBLE => "E*", OM::INT8 => "c*", OM::UINT8 => "C*", OM::INT32 => "l<*", OM::INT64 => "q<*" }[t.dtype]
        raise Error, "#{t.name}: data type #{t.dtype}" unless pack
        Const.new(t.dims, t.data.unpack(pack))
      end

      def ints(node, i, attr = nil)
        return node[attr] if attr && node[attr]
        node.inputs[i].to_s.empty? ? nil : (const(node.inputs[i]) or fail!(node, "input #{i} is not constant")).data.map(&:to_i)
      end

      def op(kind, node, src, dims, a = {})
        out = node.outputs[0]
        @dims[out] = dims
        @ops << Op.new(kind, out, src, out, a)
      end

      def same(node, name, dims = nil)
        @alias[node.outputs[0]] = name
        @dims[node.outputs[0]] = dims if dims
      end

      # the zero points of a Q / DQ node
      def quantization(node)
        s = (const(node.inputs[1]) or fail!(node, "a computed scale")).data
        zname = node.inputs[2].to_s
        z = zname.empty? ? [0] : const(zname).data
        type = zname.empty? ? OM::UINT8 : @g.initializers[zname]&.dtype || OM::UINT8
        [s, z, type]
      end

      def read(n)
        return fail!(n, "domain #{n.domain}") unless ["", "ai.onnx", "com.microsoft"].include?(n.domain)
        x = n.inputs[0]
        case n.op_type
        when "Constant"
          t = n["value"] or fail!(n, "no value")
          @const[n.outputs[0]] = tensor(t)
        when "QuantizeLinear" then quantize(n)
        when "DequantizeLinear" then dequantize(n)
        when "Identity", "Dropout", "Cast"
          const(x) ? @const[n.outputs[0]] = const(x) : same(n, x)
        when "Conv" then conv(n)
        when "ConvTranspose" then conv_transpose(n)
        when "Gemm" then gemm(n)
        when "MatMul" then dense(n, value(x), const(n.inputs[1]), nil, 1)
        when "BatchNormalization" then batch_norm(n)
        when "Add", "Mul", "Sub", "Div" then binary(n)
        when *UNARY then unary(n, value(x))
        when "MaxPool", "AveragePool" then pool(n)
        when "GlobalAveragePool" then average(n, value(x))
        when "ReduceMean" then reduce_mean(n)
        when "Flatten", "Reshape", "Squeeze", "Unsqueeze", "Transpose" then view(n)
        when "Concat"
          fail!(n, "axis #{n["axis"]}: only channels") unless [1, -3].include?(n["axis"])
          src = n.inputs.map { |i| value(i) }
          op("concat", n, src, [src.sum { |s| @dims[s][0] }] + @dims[src[0]][1..])
        when "Slice" then slice(n)
        when "Split" then split(n)
        when "Resize", "Upsample" then resize(n)
        else fail!(n, "not supported")
        end
      end

      def quantize(n)
        return @const[n.outputs[0]] = const(n.inputs[0]) if const(n.inputs[0]) # rounding a constant to its own scale
        s, z, type = quantization(n)
        fail!(n, "a scale for each channel of an activation") if s.size > 1
        lo, hi = { OM::UINT8 => [0, 255], OM::INT8 => [-128, 127] }[type] || fail!(n, "to data type #{type}: only 8 bits")
        same(n, n.inputs[0])
        return if @views.key?(resolve(n.inputs[0]))
        v = value(n.inputs[0])
        r = [(lo - z[0]) * s[0], (hi - z[0]) * s[0]]
        old = @range[v]
        @range[v] = old ? [[old[0], r[0]].max, [old[1], r[1]].min] : r
      end

      def resolve(name)
        name = @alias[name] while @alias.key?(name)
        name
      end

      def dequantize(n)
        c = const(n.inputs[0]) or return same(n, n.inputs[0])
        s, z, = quantization(n)
        data = z.all?(&:zero?) ? c.data : nil
        axis = (n["axis"] || 1) % [c.dims.size, 1].max
        fail!(n, "a constant's scales of #{s.size}, zero points of #{z.size}") unless [1, c.dims[axis]].include?(s.size) && [1, s.size].include?(z.size)
        inner = (c.dims[axis + 1..] || []).reduce(1, :*)
        data ||= c.data.each_with_index.map { |v, i| v - (z.size == 1 ? z[0] : z[i / inner % z.size]) }
        @const[n.outputs[0]] = Const.new(c.dims, data, s, s.size == 1 ? nil : axis)
      end

      def square(n, v, what)
        v ||= [1, 1]
        fail!(n, "#{what} #{v}: only the same on both axes") unless v.uniq.size == 1
        v[0]
      end

      def pads(n)
        fail!(n, "auto_pad #{n["auto_pad"]}") unless ["", "NOTSET", "VALID"].include?(n["auto_pad"].to_s)
        p = n["pads"] || [0, 0]
        fail!(n, "pads #{p}: only the same on all sides") unless p.uniq.size == 1
        p[0]
      end

      # a kernel with zeros between its taps, for a dilation
      def spread(c, d)
        return c if d == 1
        co, ci, kh, kw = c.dims
        h, w = (kh - 1) * d + 1, (kw - 1) * d + 1
        out = Array.new(co * ci * h * w, 0)
        c.data.each_with_index do |v, i|
          y, x = (i / kw % kh) * d, (i % kw) * d
          out[(i / (kh * kw) * h + y) * w + x] = v
        end
        Const.new([co, ci, h, w], out, c.scale, c.axis)
      end

      def conv(n)
        x = value(n.inputs[0])
        w = const(n.inputs[1]) or fail!(n, "computed weights")
        fail!(n, "weights #{w.dims}: only 2-D convolutions") unless w.dims.size == 4
        w = spread(w, square(n, n["dilations"], "dilations"))
        s, p = square(n, n["strides"], "strides"), pads(n)
        c, h, wd = @dims[x]
        g = n["group"] || 1
        fail!(n, "#{c} channels into weights #{w.dims} of #{g} groups") unless w.dims[1] * g == c
        op("conv", n, [x], [w.dims[0], (h + 2 * p - w.dims[2]) / s + 1, (wd + 2 * p - w.dims[3]) / s + 1],
           { w: w, b: const(n.inputs[2])&.floats, stride: s, pad: p, groups: g, perm: nil })
      end

      def conv_transpose(n)
        x = value(n.inputs[0])
        w = const(n.inputs[1]) or fail!(n, "computed weights")
        fail!(n, "groups") unless (n["group"] || 1) == 1
        fail!(n, "output_shape") if n["output_shape"]
        square(n, n["dilations"], "dilations") == 1 or fail!(n, "dilations")
        k = square(n, w.dims[2..], "a kernel")
        s, p, extra = square(n, n["strides"], "strides"), pads(n), square(n, n["output_padding"] || [0, 0], "output_padding")
        _, h, wd = @dims[x]
        size = ->(v) { (v - 1) * s - 2 * p + k + extra }
        op("convT", n, [x], [w.dims[1], size.call(h), size.call(wd)],
           { w: w, b: const(n.inputs[2])&.floats, stride: s, pad: p, groups: 1, extra: extra, perm: [1, 0, 2, 3] })
      end

      # y = x W^T + b: a convolution over the whole map. axis: the outputs' one in w
      def dense(n, x, w, b, axis)
        fail!(n, "computed weights") unless w && w.dims.size == 2
        c, h, wd = @dims[x]
        n_out, n_in = w.dims[axis], w.dims[1 - axis]
        fail!(n, "#{n_in} inputs from #{@dims[x]}") unless c * h * wd == n_in
        fail!(n, "rows of #{@dims[x]}: only after Flatten") unless h * wd == 1 || @flat&.key?(resolve_flat(n.inputs[0]))
        op("conv", n, [x], [n_out, 1, 1], { w: w, b: b, stride: 1, pad: 0, groups: 1, perm: axis.zero? ? nil : [1, 0], shape: [n_out, c, h, wd] })
      end

      def resolve_flat(name)
        name = @alias[name] while !@flat.key?(name) && @alias.key?(name)
        name
      end

      def gemm(n)
        fail!(n, "alpha, beta or transA") unless (n["alpha"] || 1.0) == 1.0 && (n["beta"] || 1.0) == 1.0 && (n["transA"] || 0).zero?
        dense(n, value(n.inputs[0]), const(n.inputs[1]), const(n.inputs[2])&.floats, (n["transB"] || 0) == 1 ? 0 : 1)
      end

      def scaling(n, x, k, b)
        c = @dims[x][0]
        op("conv", n, [x], @dims[x], { w: Const.new([c, 1, 1, 1], k), b: b, stride: 1, pad: 0, groups: c, perm: nil })
      end

      def batch_norm(n)
        x = value(n.inputs[0])
        s, b, mean, var = (1..4).map { |i| (const(n.inputs[i]) or fail!(n, "computed parameters")).floats }
        k = s.zip(var).map { |v, q| v / Math.sqrt(q + (n["epsilon"] || 1e-5)) }
        scaling(n, x, k, b.zip(mean, k).map { |v, m, f| v - m * f })
        @ops.last.a[:const] = true
      end

      def binary(n)
        ca, cb = n.inputs.map { |i| const(i) }
        t = n.op_type
        fail!(n, "of two constants") if ca && cb
        if ca || cb
          fail!(n, "a constant over a value") if ca && t == "Div"
          x = value(n.inputs[ca ? 1 : 0])
          k = channels(n, ca || cb, @dims[x])
          return same(n, x) if t == "Mul" && k.all? { |v| v == 1.0 } || t == "Add" && k.all?(&:zero?)
          one = [1.0] * k.size
          case t
          when "Add" then scaling(n, x, one, k)
          when "Sub" then ca ? scaling(n, x, one.map(&:-@), k) : scaling(n, x, one, k.map(&:-@))
          when "Mul" then scaling(n, x, k, nil)
          when "Div" then scaling(n, x, k.map { |v| 1.0 / v }, nil)
          end
          @ops.last.a[:const] = true
          return
        end
        fail!(n, "of two values") unless %w[Add Mul].include?(t)
        a, b = n.inputs.map { |i| value(i) }
        a, b = b, a if t == "Mul" && @dims[a][1..] == [1, 1]
        ok = @dims[a] == @dims[b] || (t == "Mul" && @dims[b] == [@dims[a][0], 1, 1])
        fail!(n, "shapes #{@dims[a]} and #{@dims[b]}") unless ok
        op(t.downcase, n, [a, b], @dims[a])
      end

      # a constant operand as a number for each channel
      def channels(n, c, dims)
        v = c.floats
        return v * dims[0] if v.size == 1
        d = c.dims.drop_while { |i| i == 1 }
        ok = v.size == dims[0] && (d == [dims[0], 1, 1] || (dims[1..] == [1, 1] && d.first == dims[0]))
        fail!(n, "a constant of #{c.dims} with #{dims}: only one number, or one for each channel") unless ok
        v
      end

      def unary(n, x)
        e = Expr.from_onnx(n, [IN], ->(name) { const(name)&.data&.first&.to_f })
        e = [:max, IN, [:const, n["min"]]] if n.op_type == "Clip" && n["min"]
        e = [:min, e, [:const, n["max"]]] if n.op_type == "Clip" && n["max"]
        zero = [:max, IN, [:const, 0.0]]
        fn = e == zero ? MetisOnnx.relu : e[0] == :min && e[1] == zero ? MetisOnnx.relu(e[2][1]) : Fn.new(e)
        op("unary", n, [x], @dims[x], { fn: fn })
      end

      def pool(n)
        x = value(n.inputs[0])
        k = square(n, n["kernel_shape"], "a kernel")
        s, p = square(n, n["strides"], "strides"), pads(n)
        fail!(n, "dilations") unless square(n, n["dilations"], "dilations") == 1
        c, h, w = @dims[x]
        size = [h, w].map { |v| (v + 2 * p - k).fdiv(s) }
        fail!(n, "ceil_mode") if (n["ceil_mode"] || 0) == 1 && size.any? { |v| v % 1 != 0 }
        dims = [c] + size.map { |v| v.floor + 1 }
        return op("maxpool", n, [x], dims, { k: k, s: s, p: p }) if n.op_type == "MaxPool"
        return average(n, x) if p.zero? && k == h && k == w
        fail!(n, "an average that leaves the padding out") if p.positive? && (n["count_include_pad"] || 0).zero?
        op("avgpool", n, [x], dims, { k: k, s: s, p: p })
      end

      def reduce_mean(n)
        x = value(n.inputs[0])
        axes = ints(n, 1, "axes")&.map { |a| a % 4 }&.sort
        fail!(n, "axes #{axes.inspect}: only the image's") unless axes == [2, 3]
        average(n, x)
      end

      # over the whole map: a depthwise convolution (that can give 0..255), or for a large one the lowering's two steps
      def average(n, x)
        c, h, w = @dims[x]
        return op("gap", n, [x], [c, 1, 1]) if h * w > MG::Lower::GAP_MAX_AREA
        op("conv", n, [x], [c, 1, 1], { w: Const.new([c, 1, h, w], [1] * (c * h * w), [1.0 / (h * w)]), b: nil, stride: 1, pad: 0, groups: c, perm: nil })
      end

      # Reshape and its kin: a flattened map is the map itself, and channels in groups are remembered until they are put back
      def view(n)
        name = resolve(n.inputs[0])
        v = @views[name] || View.new(name, @dims.fetch(name) { fail!(n, "of #{name}") }, nil)
        c, h, w = @dims[v.src]
        order = v.order || (0...c).to_a
        lead = v.dims[0...-2]
        case n.op_type
        when "Transpose"
          perm = n["perm"]
          return same(n, name) if v.dims == [c, 1, 1] && perm.nil?
          r = lead.size
          fail!(n, "perm #{perm}: only channels in groups") unless perm && perm.sort == (0..r + 2).to_a && perm[0].zero? && perm[-2..] == [r + 1, r + 2]
          axes = perm[1..r].map { |a| a - 1 }
          st = Array.new(r) { |i| lead[i + 1..].reduce(1, :*) }
          to = axes.map { |a| lead[a] }
          at = to.reduce([0]) { |acc, _| acc } && (0...c).map do |i|
            rest = i
            to.each_index.sum { |d| q, rest = rest.divmod(to[d + 1..].reduce(1, :*)); q * st[axes[d]] }
          end
          return keep(n, v.src, to + [h, w], at.map { |i| order[i] })
        when "Flatten"
          fail!(n, "axis") unless (n["axis"] || 1) == 1
          to = [c * h * w]
        when "Squeeze", "Unsqueeze" then to = h * w == 1 ? [c] : fail!(n, "of a map")
        else
          to = (const(n.inputs[1]) or fail!(n, "a computed shape")).data.dup
          full = [1] + v.dims
          to = to.each_with_index.map { |t, i| t.zero? ? full[i] : t }
          total = v.dims.reduce(1, :*)
          known = to[1..].reject { |t| t == -1 }.reduce(1, :*)
          fail!(n, "to #{to}: the batch stays") unless (to[0] == 1 || to[0] == -1 || to[1..].include?(-1) || known == total) && to.size > 1
          to = to[1..].map { |t| t == -1 ? total / known : t }
        end
        if to.reduce(1, :*) == c * h * w && (to.size == 1 || to == [c, h, w]) && order == (0...c).to_a
          if to.size == 1 && h * w > 1
            (@flat ||= {})[n.outputs[0]] = true
          end
          return same(n, v.src)
        end
        fail!(n, "#{v.dims} to #{to}") unless to.size > 2 && to[-2..] == [h, w] && to[0...-2].reduce(:*) == c
        keep(n, v.src, to, order)
      end

      def keep(n, src, dims, order)
        out = n.outputs[0]
        if dims.size == 3 && dims[0] == order.size
          return same(n, src) if order == (0...order.size).to_a
          return op("permute", n, [src], dims, { order: order })
        end
        @views[out] = View.new(src, dims, order)
      end

      def slice(n)
        x = value(n.inputs[0])
        st, en, axes, steps = ints(n, 1, "starts"), ints(n, 2, "ends"), ints(n, 3, "axes"), ints(n, 4)
        fail!(n, "axes #{axes.inspect}: only channels") unless [[1], [-3]].include?(axes) && (steps.nil? || steps == [1])
        c = @dims[x][0]
        a, b = [st[0], en[0]].map { |v| (v.negative? ? v + c : v).clamp(0, c) }
        op("slice", n, [x], [b - a] + @dims[x][1..], { start: a, end: b })
      end

      def split(n)
        x = value(n.inputs[0])
        fail!(n, "axis #{n["axis"]}: only channels") unless [1, -3].include?(n["axis"])
        c = @dims[x][0]
        sizes = ints(n, 1, "split") || [c / n.outputs.size] * n.outputs.size
        at = 0
        n.outputs.zip(sizes) do |out, s|
          @dims[out] = [s] + @dims[x][1..]
          @ops << Op.new("slice", out, [x], out, { start: at, end: at += s })
        end
      end

      def resize(n)
        x = value(n.inputs[0])
        c, h, w = @dims[x]
        i = n.op_type == "Upsample" ? 1 : 2
        scales = n["scales"] || (n.inputs[i].to_s.empty? ? nil : const(n.inputs[i])&.data)
        scales = nil if scales&.empty?
        sizes = n.op_type == "Resize" ? ints(n, 3) : nil
        fail!(n, "a computed size") unless scales || sizes
        oh, ow = sizes ? sizes[2..] : [(h * scales[2]).floor, (w * scales[3]).floor]
        mode = n["mode"] || "nearest"
        at = n["coordinate_transformation_mode"] || (n.op_type == "Upsample" ? "asymmetric" : "half_pixel")
        if mode == "nearest"
          f = oh / h
          near = n["nearest_mode"] || "round_prefer_floor"
          whole = oh == f * h && ow == f * w && ((at == "asymmetric" && near == "floor") || (at.include?("half_pixel") && near.start_with?("round")) || n.op_type == "Upsample")
          fail!(n, "nearest, #{[h, w]} to #{[oh, ow]}, #{at}, #{near}") unless whole
          return op("upsample", n, [x], [c, oh, ow], { scale: f })
        end
        fail!(n, "mode #{mode}, #{at}") unless mode == "linear" && %w[half_pixel pytorch_half_pixel align_corners].include?(at)
        op("resize", n, [x], [c, oh, ow], { out_hw: [oh, ow], align: at == "align_corners" })
      end

      # --------------------------------------------------------------------------------------------- fusing
      def users
        u = Hash.new { |h, k| h[k] = [] }
        @ops.each { |o| o.src.uniq.each { |s| u[s] << o } }
        @outputs.each { |o| u[o] << :output }
        u
      end

      # an op whose operands are all functions of one value is a function of that value: x * hardsigmoid(x), a Gelu in pieces
      def functions
        loop do
          u = users
          by = @ops.to_h { |o| [o.out, o] }
          # [the value, the function, the op that is gone then] of an operand
          parts = lambda do |v, o|
            f = by[v]
            whole = f && u[v] == [o]
            next [v, nil, nil] unless whole && (f.kind == "unary" || constant?(f))
            [f.src[0], function(f), f]
          end
          found = @ops.each do |o|
            next unless %w[mul add].include?(o.kind) || o.kind == "unary" || constant?(o)
            p = o.src.map { |v| parts.call(v, o) }
            next if p.none? { |_, _, f| f }
            if o.src.size == 2 # x itself may be one of the two
              vs = o.src.zip(p).map { |v, (x, _, _)| [v, x] }
              x = (vs[0] & vs[1]).first or next
              e = o.src.zip(p).map { |v, (_, g, _)| v == x ? IN : g.expr }
              gone = o.src.zip(p).filter_map { |v, (_, _, f)| f unless v == x }
              break [o, x, Fn.new([o.kind.to_sym, *e]), gone]
            end
            next if constant?(p[0][2]) && constant?(o) # two scales in a row: the convolution's
            next if p[0][1].relu && constant?(o) # a relu stays a relu
            break [o, p[0][0], function(o).after(p[0][1]), [p[0][2]]]
          end
          break unless found.size == 4 && found[2].is_a?(Fn)
          o, x, fn, gone = found
          o.kind, o.src, o.a = "unary", [x], { fn: fn }
          @ops.reject! { |q| gone.any? { |g| g.equal?(q) } }
        end
      end

      # one scale and one bias for all channels
      def constant?(o) = o.kind == "conv" && o.a[:const] && o.a[:w].data.uniq.size == 1 && (o.a[:b] || [0.0]).uniq.size == 1

      def function(o)
        return o.a[:fn] if o.kind == "unary"
        k, b = o.a[:w].data[0], (o.a[:b] || [0.0])[0]
        e = k == 1.0 ? IN : [:mul, IN, [:const, k]]
        Fn.new(b.zero? ? e : [:add, e, [:const, b]])
      end

      # activations and constants into the convolution before them; relus into adds; the rest become convolutions of their own
      def fuse
        loop do
          u = users
          pair = @ops.each do |c|
            next unless %w[conv convT add].include?(c.kind) && u[c.out].size == 1 && (f = u[c.out][0]) != :output
            break [c, f] if absorb?(c, f)
          end
          break unless pair[0].is_a?(Op) && pair.size == 2 && pair[1].is_a?(Op) && absorb?(*pair)
          absorb(*pair)
        end
        @ops.each { |o| alone(o) if o.kind == "unary" }
      end

      def absorb?(c, f)
        return false unless f.src == [c.out] && c.a[:fn].nil?
        return f.kind == "unary" && f.a[:fn].relu && f.a[:fn].clip.nil? if c.kind == "add"
        f.kind == "unary" || (f.kind == "conv" && f.a[:const] && !c.a[:const])
      end

      def absorb(c, f)
        if f.kind == "unary"
          c.a[:fn] = f.a[:fn]
          c.a[:pre] = @range[c.out]
          c.a[:pre_out] = c.out
        else # a scale and a bias
          k, b = f.a[:w].data, f.a[:b]
          n = k.size
          c.a[:b] = (c.a[:b] || [0.0] * n).zip(k, b || [0.0] * n).map { |v, s, d| v * s + d }
          c.a[:gain] = (c.a[:gain] || [1.0] * n).zip(k).map { |p, q| p * q }
          if (r = @range[c.out]) # what the result can be, if nothing says it better
            ends = k.zip(b || [0.0] * n).flat_map { |s, d| r.map { |v| v * s + d } }
            @range[f.out] ||= ends.minmax
          end
        end
        c.out = c.name = f.out
        @ops.delete_if { |o| o.equal?(f) }
      end

      def alone(o)
        c = @dims[o.src[0]][0]
        o.kind = "conv"
        o.a = { w: Const.new([c, 1, 1, 1], [1.0] * c), b: nil, stride: 1, pad: 0, groups: c, perm: nil, fn: o.a[:fn], pre: @range[o.src[0]] }
      end

      def drop_unused
        loop do
          u = users
          n = @ops.size
          @ops.select! { |o| u.key?(o.out) && !u[o.out].empty? }
          break if n == @ops.size
        end
      end

      # --------------------------------------------------------------------------------------------- types and scales
      # which values are 0..255: a relu's (its own, or a quantization that starts at 0), and what only moves such values
      def types
        @ops.each do |o|
          case o.kind
          when "conv", "convT", "add"
            fn = o.a[:fn]
            r = @range[o.out]
            next unless fn.nil? ? r && r[0] >= 0 : fn.relu
            o.a[:relu] = true
            hi = [fn&.clip, r && r[1]].compact.min
            o.a[:clip] = hi
            o.a[:fn] = nil
          end
        end
        by = @ops.to_h { |o| [o.out, o] }
        @u8 = {}
        demoted = {}
        loop do
          @ops.each do |o|
            @u8[o.out] = !demoted[o.out] &&
                         case o.kind
                         when "conv", "convT", "add" then o.a[:relu] == true
                         when "maxpool", "avgpool", "upsample", "slice", "permute" then @u8[o.src[0]] == true
                         when "concat" then o.src.all? { |s| @u8[s] }
                         else false
                         end
          end
          bad = @ops.flat_map do |o|
            case o.kind
            when "concat", "resize", "maxpool", "avgpool", "upsample", "slice" then @u8[o.out] ? [] : o.src.select { |s| @u8[s] }
            else []
            end
          end
          bad += @outputs.select { |v| @u8[v] }
          break if bad.empty?
          bad.each do |v|
            raise Error, "#{v}: a sum with a relu whose result has to be int8" if by[v].kind == "add"
            demoted[v] = true
          end
        end
        demoted.each_key do |v|
          o = by[v]
          next unless o.a[:relu]
          hi = o.a[:clip] || Float::INFINITY
          most = [hi, range(v)&.last || hi].min
          o.a.merge!(relu: nil, clip: nil, fn: MetisOnnx.relu(hi.finite? ? hi : nil), pre: [-most, most])
        end
      end

      def root(v)
        v = @up[v] while @up[v]
        v
      end

      def range(v) = @range[v] || (o = @ops.find { |q| q.out == v }) && derived(o)

      # a value without a quantization of its own
      def derived(o)
        case o.kind
        when "maxpool", "avgpool", "upsample", "slice", "resize", "permute", "gap" then range(o.src[0])
        when "conv", "convT"
          fn, pre = o.a[:fn], o.a[:pre]
          fn ||= MetisOnnx.relu(o.a[:clip]) if o.a[:relu]
          return nil unless fn && pre
          ys = (0..256).map { |i| fn.call(pre[0] + (pre[1] - pre[0]) * i / 256.0) }
          ys.minmax
        end
      end

      def scales
        @up = {}
        @ops.each do |o|
          next unless SHARED.include?(o.kind)
          (o.src + [o.out]).each_cons(2) { |a, b| (x, y = root(a), root(b)) && x != y && @up[x] = y }
        end
        need = Hash.new(0.0)
        ([@input] + @ops.map(&:out)).each do |v|
          r = range(v) or next
          s = @u8[v] ? r[1] / 255.0 : [r[1], -r[0]].max / 127.0
          need[root(v)] = [need[root(v)], s].max
        end
        @scale = need
        ([@input] + @ops.map(&:out)).each do |v|
          raise Error, "#{v}: not quantized (no QuantizeLinear reads it)" unless need[root(v)].positive?
        end
        @ops.each do |o|
          next unless o.kind == "add" && o.a[:clip] && o.a[:clip] < 254.0 * scale(o.out) && @range[o.out].nil?
          raise Error, "#{o.out}: a sum clipped at #{o.a[:clip]}"
        end
      end

      # Values whose range is lopsided (a hard swish's) get a zero point: stored is real / scale + zero. Whoever reads one takes it out in its
      # bias and pads with it, so only values between convolutions and products can have one
      def zeros
        @zero = Hash.new(0)
        u = users
        shared = @up.keys + @up.values
        @ops.each do |o|
          v = o.out
          next if !%w[conv mul].include?(o.kind) || @u8[v] || shared.include?(v) || !u[v].all? { |q| q != :output && %w[conv mul].include?(q.kind) }
          lo, hi = range(v)
          lo, hi = [lo, 0.0].min, [hi, 0.0].max
          s = (hi - lo) / 255
          next if s > 0.8 * @scale[v]
          @scale[v] = s
          @zero[v] = -128 + (-lo / s).round
        end
      end

      def scale(v) = @scale.fetch(root(v))
      def dtype(v) = @u8[v] ? "uint8" : "int8"

      # --------------------------------------------------------------------------------------------- the graph's nodes
      # int8 weights, outputs first, and a scale for each output
      def weights(a)
        w = a[:w]
        dims = w.dims
        n = dims[a[:perm] ? a[:perm][0] : 0]
        out_axis = a[:perm] ? a[:perm][0] : 0
        kept = w.scale && (w.axis.nil? || w.axis == out_axis)
        data = kept ? w.data : w.floats
        data = MG::ND.new(kept ? "int32" : "float64", dims, data).transpose(*a[:perm]).data if a[:perm]
        dims = a[:shape] || (a[:perm] ? a[:perm].map { |p| dims[p] } : dims)
        per = data.size / n
        s = kept ? (w.scale.size == 1 ? w.scale * n : w.scale.dup) : [1.0] * n
        whole = kept && data.min >= -127 && data.max <= 127
        unless whole
          most = Array.new(n) { |o| data[o * per, per].map(&:abs).max.to_f }
          typical = most.reject(&:zero?).sort.then { |v| v[v.size / 2] || 1.0 }
          k = most.map { |v| v < 1e-9 * typical ? typical / 127 : v / 127 } # an output without weights: any scale
          data = data.each_with_index.map { |v, i| (v / k[i / per]).round(half: :even).clamp(-127, 127).to_i }
          s = s.zip(k).map { |p, q| p * q }
        end
        s = s.zip(a[:gain]).map { |p, q| p * q } if a[:gain]
        if s.any?(&:negative?) # (m is positive in every kernel)
          data = data.each_with_index.map { |v, i| s[i / per].negative? ? -v : v }
          s = s.map(&:abs)
        end
        [dims, data, s]
      end

      # A 1x1 convolution that only an add reads runs with it as one when its multipliers are 1 / whole numbers: weights to fit
      def for_residual(o, dims, data, s, sx)
        return [data, s] unless o.kind == "conv" && dims[2..] == [1, 1] && o.a[:groups] == 1 && o.a[:stride] == 1 && !o.a[:relu] && o.a[:fn].nil?
        return [data, s] unless @dims[o.out][1..].reduce(:*) >= FUSE_MIN_HW && (u = users[o.out]).size == 1 && u[0] != :output && u[0].kind == "add"
        other = u[0].src.find { |v| v != o.out } or return [data, s]
        rival = @ops.index { |q| q.out == other } # of two such convolutions the later one
        return [data, s] if rival.nil? || (@ops[rival].kind == "conv" && @ops[rival].a[:w].dims[2..] == [1, 1] && rival > @ops.index { |q| q.equal?(o) } && users[other].size == 1)
        sy = scale(other)
        per = dims[1]
        k = s.each_with_index.map { |v, i| (127 * sy / (sx * v * [data[i * per, per].map(&:abs).max, 1].max)).floor.clamp(0, 127) }
        return [data, s] if k.any?(&:zero?)
        to = k.map { |v| sy / (v * sx) }
        [data.each_with_index.map { |v, i| (v * s[i / per] / to[i / per]).round(half: :even).clamp(-127, 127) }, to]
      end

      def node(o)
        layer = case o.kind
                when "conv", "convT" then conv_layer(o)
                when "permute"
                  c = o.a[:order].size
                  w = Array.new(c * c, 0)
                  o.a[:order].each_with_index { |i, j| w[j * c + i] = 1 }
                  layer([c, c, 1, 1], w, [scale(o.src[0]) / scale(o.out)] * c, [0.0] * c, 1, 0, 1, @u8[o.out], nil, nil)
                when "add" then { "relu" => @u8[o.out] == true, "scales" => o.src.map { |v| scale(v) / scale(o.out) } }
                when "mul" then { "scale" => scale(o.src[0]) * scale(o.src[1]) / scale(o.out), "zeros" => (o.src + [o.out]).map { |v| @zero[v] } }
                when "gap" then { "out" => "int8", "scale" => scale(o.src[0]) / scale(o.out) }
                when "maxpool", "avgpool" then { "k" => o.a[:k], "s" => o.a[:s], "p" => o.a[:p] }
                when "upsample" then { "scale" => o.a[:scale] }
                when "resize" then { "out_hw" => o.a[:out_hw], "align" => o.a[:align] }
                when "slice" then { "start" => o.a[:start], "end" => o.a[:end] }
                when "concat" then {}
                end
        MG::GNode.new(o.kind == "permute" ? "conv" : o.kind, o.out, o.src.dup, @dims[o.out], dtype(o.out), layer)
      end

      def layer(dims, w, m, b, stride, pad, groups, relu, clip, lut)
        f = ->(v) { MG::ND.new("float32", [v.size], v.map { |x| MG.f32(x) }) }
        { "w" => MG::ND.new("int8", dims, w), "m" => f.call(m), "b" => f.call(b), "stride" => stride, "padding" => pad, "groups" => groups,
          "relu" => relu == true, "clip_hi" => clip, "lut" => lut, "out" => "int8", "post" => nil }
      end

      # The range of a convolution's sums that no quantization gives: what its weights can make of its input's, without the ends where the
      # function's value, held to its result's range, stays within half a step
      def reach(o)
        x, y = @range[o.src[0]], @range[o.out]
        return nil unless x && y && o.kind == "conv"
        _, data, s = weights(o.a)
        ends = data.each_slice(data.size / s.size).with_index.flat_map do |ws, c|
          b = (o.a[:b] || [])[c] || 0.0
          pos, neg = [:positive?, :negative?].map { |sign| ws.select(&sign).sum * s[c] }
          top, low = [x[1], 0.0].max, [x[0], 0.0].min # (padding is 0)
          [b + pos * low + neg * top, b + pos * top + neg * low]
        end
        lo, hi = ends.minmax
        return nil unless hi > lo
        at = Array.new(4097) { |i| lo + (hi - lo) * i / 4096 }
        ys = at.map { |v| o.a[:fn].call(v).clamp(*y) }
        half = (y[1] - y[0]) / 510
        flat = ->(l) { (l.index { |v| (v - l[0]).abs > half } || 1) - 1 }
        [at[flat.call(ys)], at[4096 - flat.call(ys.reverse)]]
      end

      def conv_layer(o)
        a = o.a
        sx, sy = scale(o.src[0]), scale(o.out)
        dims, data, s = weights(a)
        zero, from = @zero[o.out], @zero[o.src[0]]
        lut = nil
        if a[:fn] # the sums in steps of their range, the table from those to y's
          pre = a[:pre] || reach(o) or raise Error, "#{o.out}: a function of a value without a range"
          unit = [pre[1], -pre[0]].max / 127.0
          fn = zero.zero? ? a[:fn] : Fn.new([:add, a[:fn].expr, [:const, zero * sy]])
          lut = MetisOnnx.table(fn, unit, sy, pre[0] / unit, pre[1] / unit)
          to = unit
        else
          to = sy
          data, s = for_residual(o, dims, data, s, sx)
        end
        clip = a[:clip] / sy if a[:relu] && a[:clip] && a[:clip] < 254.9 * sy
        m = s.map { |v| v * sx / to }
        b = (a[:b] || [0.0] * dims[0]).map { |v| v / to }
        b = b.map { |v| v + zero } unless a[:fn]
        b = b.zip(m, data.each_slice(data.size / m.size)).map { |v, k, ws| v - k * from * ws.sum } unless from.zero?
        l = layer(dims, data, m, b, a[:stride], a[:pad], a[:groups], a[:relu], clip, lut)
        l["pad_val"] = from
        l["output_padding"] = a[:extra] if o.kind == "convT"
        l
      end
    end
  end
end
