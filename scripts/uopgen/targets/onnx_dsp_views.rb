# frozen_string_literal: true
# Values onnx_dsp.rb keeps as feature maps: a View says where the elements of a tensor lie in some maps, so that Reshape, Transpose, Slice,
# Split, Squeeze and Concat of maps are no work until a kernel reads the result (a channel shuffle is a selection of channels; the heads of
# an attention are ranges of them); an Expr is an elementwise expression that is not computed yet. Maps makes the calls.
require_relative "onnx_dsp_maps"

module UopGen
  module OnnxDSPViews
    CV = OnnxDSPConv
    C8 = OnnxDSPConv8
    MP = OnnxDSPMaps
    OPS = OnnxDSPOps
    IT = [:in, 0].freeze

    # an axis of a tensor moves along the channels (:c) or the pixels (:p) of the maps, by at[i] at index i (at[0] = 0); nil: of size 1
    Axis = Struct.new(:kind, :at)

    # parts: maps (OnnxDSP::Val) of the same pixels, their channels numbered through; c0, p0: the first element's; expr: what is then done
    # to each element; from: the channel that each number stands for, when they are in no regular order
    View = Struct.new(:parts, :axes, :c0, :p0, :expr, :from) do
      # a whole map
      def self.of(val)
        g = CV.geom(val.dims)
        d = val.dims
        axes = if d.size == 4 then [[:p, d[0], g.h * g.w], [:c, d[1], 1], [:p, d[2], d[3]], [:p, d[3], 1]]
               else d.each_with_index.map { |n, i| i == d.size - 1 ? [:c, n, 1] : [:p, n, d[i + 1..-2].reduce(1, :*)] }
               end
        new([val], [], 0, 0, IT).with(axes.map { |k, n, st| Axis.new(k, Array.new(n) { |i| i * st }) })
      end

      # maps of [rows, columns], one for each index of lead
      def self.stack(vals, lead)
        t, d = vals[0].dims
        at = lead.each_index.map { |i| Axis.new(:c, Array.new(lead[i]) { |j| j * lead[i + 1..].reduce(1, :*) * d }) }
        new(vals, [], 0, 0, IT).with(at + [Axis.new(:p, (0...t).to_a), Axis.new(:c, (0...d).to_a)])
      end

      def dims = axes.map { |a| a.at.size }

      # the parts' scale and zero point when nothing is left to do to them
      def q = expr == IT && parts.all? { |v| v.q == parts[0].q } ? parts[0].q : nil

      def with(list)
        c, p = c0, p0
        list = list.map do |a|
          c += a.at[0] if a.kind == :c
          p += a.at[0] if a.kind == :p
          a.kind.nil? || a.at.size == 1 ? Axis.new(nil, [0]) : Axis.new(a.kind, a.at.map { |v| v - a.at[0] })
        end
        self.class.new(parts, list, c, p, expr, from)
      end

      def then_do(e) = self.class.new(parts, axes, c0, p0, e, from)
      def transpose(perm) = with(perm.map { |i| axes[i] })
      def pick(axis, at) = with(axes.each_with_index.map { |a, i| i == axis ? Axis.new(a.kind || :c, at.map { |j| a.at[j] }) : a })

      # as shape nd, or nil when an axis of it would not stay within the channels or the pixels
      def reshape(nd)
        return renumbered.reshape(nd) unless renumbered.equal?(self)

        old = axes.reject { |a| a.at.size == 1 }
        out = []
        i = 0
        while i < nd.size
          next (out << Axis.new(nil, [0]); i += 1) if nd[i] == 1

          ax = old.shift
          n, new = nd[i], [nd[i]]
          i += 1
          until n == ax.at.size
            if n < ax.at.size
              new << nd[i]
              n *= nd[i]
              i += 1
            else
              b = old.shift
              return nil unless b.kind == ax.kind

              ax = Axis.new(ax.kind, ax.at.flat_map { |x| b.at.map { |y| x + y } })
            end
          end
          strides = OPS.strides(new)
          split = new.each_index.map { |k| Array.new(new[k]) { |j| ax.at[j * strides[k]] } }
          return nil unless split.reduce([0]) { |s, a| s.flat_map { |x| a.map { |y| x + y } } } == ax.at

          out.concat(split.map { |a| Axis.new(ax.kind, a) })
        end
        with(out)
      end

      def channel(i) = from ? from[i] : i

      # an axis of channels at uneven steps, numbered anew: any split of it is a stride then
      def renumbered
        cs = axes.select { |a| a.kind == :c }
        return self unless cs.size == 1 && cs[0].at.each_with_index.any? { |v, i| v != i * cs[0].at[1] }

        self.class.new(parts, axes.map { |a| a.kind == :c ? Axis.new(:c, (0...a.at.size).to_a) : a }, 0, p0, expr, cs[0].at.map { |v| channel(c0 + v) })
      end

      # [channels, pixels] when the tensor is a map as onnx_dsp_conv.rb's geom reads its shape, else nil
      def natural
        ci = axes.size == 4 ? 1 : axes.size - 1
        return nil unless axes.each_with_index.all? { |a, i| a.kind.nil? || (a.kind == :c) == (i == ci) }

        px = axes.each_with_index.reject { |_, i| i == ci }.reduce([p0]) { |s, (a, _)| s.flat_map { |x| a.at.map { |y| x + y } } }
        [axes[ci].at.map { |x| channel(c0 + x) }, px]
      end

      # the matrices of the last two axes, for each index of the others
      def matrices
        lead = axes[0..-3].reduce([[0, 0]]) { |s, a| s.flat_map { |c, p| a.at.map { |v| a.kind == :p ? [c, p + v] : [c + v, p] } } }
        lead.map { |c, p| self.class.new(parts, axes.last(2), c0 + c, p0 + p, expr, from) }
      end
    end

    # leaves: [:map, View] of the same pixels and channels, [:pixel, View] of one pixel an image, [:channel, numbers]; computed in the shape
    # flat (a map's), the tensor's is dims
    Expr = Struct.new(:expr, :leaves, :flat, :dims)

    def self.renumber(e, to)
      return e unless e.is_a?(Array)

      e[0] == :in ? [:in, to[e[1]]] : e[0] == :const ? e : [e[0], *e.drop(1).map { |x| renumber(x, to) }]
    end

    def self.compose(e, inner) = e == IT ? inner : e[0] == :const ? e : [e[0], *e.drop(1).map { |x| compose(x, inner) }]

    # val: OnnxDSP::Val's new; region: bytes [, data] -> a region; call: a kernel's name, source, arguments, threads
    class Maps
      def initialize(val, region, call)
        @val, @region, @call = val, region, call
        @fp16 = {}
        @floats = {}
      end

      def map(dims, quant = nil)
        y = @val.new(nil, 0, quant ? :q8 : :px16, dims, quant)
        y.reg = @region.call(y.bytes)
        y
      end

      def run(kernel, *vals) = @call.call(kernel[0], kernel[1], vals.map { |v| v.is_a?(Array) ? v : v.arg }, kernel[2])

      # a map in fp16, once for all that read it
      def fp16(v)
        return v if v.dtype == :px16

        x = @fp16[v.reg] ||= map(v.dims).tap { |y| run(C8.to_px(CV.geom(v.dims, true), v.q), y, v) }
        @val.new(x.reg, 0, :px16, v.dims)
      end

      # the View as a whole map if it is one, else itself
      def settle(view)
        ch, px = view.natural
        v = view.parts[0]
        return view unless ch && view.expr == IT && view.parts.size == 1

        g = CV.geom(v.dims)
        ch == (0...g.c).to_a && px == (0...g.pixels).to_a ? @val.new(v.reg, v.off, v.dtype, view.dims, v.q) : view
      end

      # a map of shape dims, in fp16 or 8 bits (quant)
      def compute(dims, leaves, expr, quant = nil)
        views, to, args = [], [], []
        leaves.each do |kind, v| # a leaf that is read twice is loaded once; what is to be done to it first joins the expression
          own = kind == :channel ? IT : v.expr
          key = kind == :channel ? [kind, v] : [kind, v.then_do(IT)]
          views << key unless views.include?(key)
          to << renumbered(own, views.index(key))
        end
        expr = substitute(expr, to)
        if quant.nil? && (y = scaled(dims, views, expr)) then return y end

        ls = views.map do |kind, v|
          if kind == :channel
            data = MP.pack_channels(v)
            args << [@region.call(data.bytesize, data), 0, data.bytesize]
            next MP::Leaf.new(:channel)
          end
          l, vals = operand(v, kind, views.size == 1 && expr == IT ? quant : nil)
          args.concat(vals)
          l
        end
        l = ls[0]
        if ls.size == 1 && expr == IT && l.kind == :map
          v = args[0]
          return @val.new(v.reg, v.off, v.dtype, dims, v.q) if v.q == quant
          return fp16(v).then { |x| @val.new(x.reg, 0, :px16, dims) } if quant.nil?

          unless v.q
            y = map(dims, quant)
            run(C8.from_px(CV.geom(dims, true), quant), y, v)
            return y
          end
        end
        y = map(dims, quant)
        if ls.size == 1 && l.kind != :channel && quant && l.q && !(expr == IT && l.q == quant)
          t = MP.pack_table(expr, l.q, quant)
          args << [@region.call(t.bytesize, t), 0, t.bytesize]
        end
        args << function(expr) if MP.function_of?(ls, expr, quant)
        run(MP.elementwise(CV.geom(dims, !quant.nil?), ls, expr, quant), y, *args)
        y
      end

      # an fp16 map times a number a channel and another one added, within bounds (a BatchNormalization, with its Relu), or nil
      def scaled(dims, views, expr)
        maps = views.select { |kind, _| kind != :channel }
        return nil unless expr != IT && maps.size == 1 && maps[0][0] == :map && maps[0][1].parts.all? { |v| v.q.nil? }

        g = CV.geom(dims)
        k, b, lo, hi = MP.linear(expr, views.map { |kind, v| kind == :channel ? v : nil }, g.c)
        return nil unless k && (lo.nil? || lo.finite?) && (hi.nil? || hi.finite?)

        l, vals = operand(maps[0][1], :map, nil)
        ks = CV.f16(k.pack("e*")).each_slice(32).map { |s| ((s + [0] * (32 - s.size)) * 2).pack("v*") }.join
        y = map(dims)
        run(MP.scaled(g, l, lo, hi), y, *vals, *[ks, MP.pack_channels(b)].map { |d| [@region.call(d.bytesize, d), 0, d.bytesize] })
        y
      end

      # an expression's table of every fp16 value, where the kernels gather from it: loaded once
      def function(expr)
        (@functions ||= {})[expr] ||= begin
          to, from = @region.call(MP::FUNCTION_REGION), @region.call(MP::FUNCTION_BYTES, -> { MP.pack_function(expr) })
          at = [to, 0, MP::FUNCTION_REGION]
          run(MP.load_function, at, [from, 0, MP::FUNCTION_BYTES])
          at
        end
      end

      # the View's elements as the rows of a matrix, whatever its shape, or nil
      def rows(view) = view.reshape([view.dims[0..-2].reduce(1, :*), view.dims.last])&.then { |v| v if v.natural }

      # a matrix [rows, columns] of a View in fp16, or nil: transposed first when its columns are pixels
      def matrix(view)
        return compute(view.dims, [[:map, view]], IT) if view.natural
        return nil unless (t = view.transpose([1, 0])).natural

        x = compute(t.dims, [[:map, t]], IT)
        y = map(view.dims)
        run(MP.transpose(CV.geom(x.dims)), y, x)
        y
      end

      # a @ b, both computed, or nil
      def product(a, b)
        return nil if a.axes.size < 2 || b.axes.size < 2

        la, lb = a.dims[0..-3], b.dims[0..-3]
        lead = OPS.broadcast(la, lb)
        na, nb, n = [la, lb, lead].map { |l| l.reduce(1, :*) }
        return nil unless [1, n].include?(na) && [1, n].include?(nb)

        as, bs = a.matrices, b.matrices
        return nil unless (as + bs).all? { |m| m.natural || m.transpose([1, 0]).natural }

        as, bs = as.map { |m| matrix(m) }, bs.map { |m| matrix(m) }
        ys = Array.new(n) do |i|
          x, w = as[na == 1 ? 0 : i], bs[nb == 1 ? 0 : i]
          map([x.dims[0], w.dims[1]]).tap { |y| run(CV.conv(CV.geom(x.dims), CV.geom(y.dims), { kh: 1, kw: 1, sh: 1, sw: 1, dh: 1, dw: 1, pt: 0, pl: 0 }, weights: CV.geom(w.dims)), y, x, w) }
        end
        settle(View.stack(ys, lead))
      end

      # f of each matrix of the last two axes ([rows, columns] in, the same out), or nil
      def each_matrix(view)
        if (v = rows(view)) # (all of them at once)
          return settle(View.of(yield(matrix(v))).reshape(view.dims))
        end
        return nil if view.axes.size < 2 || !(ms = view.matrices).all?(&:natural)

        settle(View.stack(ms.map { |m| yield(matrix(m)) }, view.dims[0..-3]))
      end

      # the View in 8 bits: its matrices each when it is not a map (what lies in no such order: gathered in one)
      def quantize(view, quant)
        return compute(view.dims, [[:map, view]], IT, quant) if view.natural
        if (v = rows(view)) then return settle(View.of(compute(v.dims, [[:map, v]], IT, quant)).reshape(view.dims)) end
        ms = view.matrices
        if !ms.all?(&:natural) && ms.all? { |m| m.transpose([1, 0]).natural } # (each matrix turned)
          turn = [*0...view.axes.size - 2, view.axes.size - 1, view.axes.size - 2]
          y = quantize(view.transpose(turn), quant)
          return settle((y.is_a?(View) ? y : View.of(y)).transpose(turn))
        end
        return settle(gathered(view) { |rows| compute(rows.dims, [[:map, rows]], IT, quant) }) unless ms.all?(&:natural)

        settle(View.stack(ms.map { |m| compute(m.dims, [[:map, m]], IT, quant) }, view.dims[0..-3]))
      end

      # the View as float32: to: shape -> its place
      def float(view)
        d = view.dims
        if view.natural
          x = compute(d, [[:map, view]], IT)
          y = yield(d)
          run(CV.from_px(CV.geom(d)), y, x)
          return y
        end
        base = view.parts[0]
        steps = view.axes.map { |a| a.at.each_with_index.all? { |v, i| v == i * a.at[1].to_i } ? a.at[1].to_i : nil }
        if view.parts.size == 1 && view.from.nil? && steps.all? && (base.dims.size != 4 || base.dims[0] == 1) # a strided read of the whole part
          c, p = base.dims.size == 4 ? [base.dims[2] * base.dims[3], 1] : [1, base.dims.last]
          x = @floats[[base.reg, view.expr]] ||= begin
            m = compute(base.dims, [[:map, View.of(base).then_do(view.expr)]], IT)
            @val.new(@region.call(m.n * 4), 0, :f32, base.dims).tap { |f| run(CV.from_px(CV.geom(base.dims)), f, m) }
          end
          y = yield(d)
          run(OPS.copy(d, view.axes.each_with_index.map { |a, i| steps[i] * (a.kind == :c ? c : p) }, view.c0 * c + view.p0 * p, x.n, "nx_view"), y, x)
          return y
        end
        float(gathered(view) { |rows| compute(rows.dims, [[:map, rows]], IT) }) { |dims| yield(dims) }
      end

      private

      # any View as one of a single map: its pixels by its channels, which the block computes
      def gathered(view)
        order = view.axes.each_index.sort_by { |i| [view.axes[i].kind == :c ? 1 : 0, i] }
        turned = view.transpose(order)
        px, ch = turned.axes.partition { |a| a.kind != :c }.map { |s| s.map { |a| a.at.size }.reduce(1, :*) }
        x = yield(turned.reshape([px, ch]))
        settle(View.of(x).reshape(turned.dims).transpose(order.each_index.sort_by { |i| order[i] })).then { |v| v.is_a?(View) ? v : View.of(v) }
      end

      def renumbered(e, j) = OnnxDSPViews.renumber(e, { 0 => j })

      def substitute(e, to)
        return e if e[0] == :const

        e[0] == :in ? to[e[1]] : [e[0], *e.drop(1).map { |x| substitute(x, to) }]
      end

      # a leaf and the maps it reads. quant: what the result is in, if they are only copied
      def operand(view, kind, quant)
        ch, px = view.natural
        starts = view.parts.each_with_object([0]) { |v, s| s << s.last + CV.geom(v.dims).c }
        from = ch.map { |c| i = starts.rindex { |s| s <= c }; [i, c - starts[i]] }
        used = from.map(&:first).uniq
        parts = used.map { |i| view.parts[i] }
        from = from.map { |i, c| [used.index(i), c] }
        if parts.map(&:q).uniq.size > 1
          if quant
            parts = parts.map { |v| v.q ? v : compute(v.dims, [[:map, View.of(v)]], IT, quant) }
            tables = parts.map { |v| v.q != quant }
            data = parts.map { |v| MP.pack_table(IT, v.q, quant) }.join
          else parts = parts.map { |v| fp16(v) }
          end
        end
        g = CV.geom(parts[0].dims, !parts[0].q.nil?)
        unless px == (0...g.pixels).to_a
          parts = parts.map { |v| map([px.size, CV.geom(v.dims).c], v.q).tap { |y| run(MP.pick(CV.geom(v.dims, !v.q.nil?), px), y, v) } }
          g = CV.geom(parts[0].dims, !parts[0].q.nil?)
        end
        return [MP::Leaf.new(kind, kind == :pixel ? CV::Geom.new(ch.size, 1, 1, px.size, g.q) : g, parts[0].q), parts] if parts.size == 1 && from.each_with_index.all? { |(_, c), i| c == i } && ch.size == g.c
        if kind == :pixel
          x = compute([px.size, ch.size], [[:map, view.reshape([px.size, ch.size])]], IT)
          return [MP::Leaf.new(:pixel, CV.geom(x.dims)), [x]]
        end

        geoms = parts.map { |v| CV.geom(v.dims, !v.q.nil?) }
        parts += [[@region.call(data.bytesize, data), 0, data.bytesize]] if tables
        [MP::Leaf.new(:select, g, tables ? quant : parts[0].q, from, geoms, tables), parts]
      end
    end
  end
end
