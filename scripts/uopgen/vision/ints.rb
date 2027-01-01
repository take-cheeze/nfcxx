# frozen_string_literal: true
# Exact integer arithmetic on images, written as ai.onnx operators. A Val is an image [1, 1, H, W] of int32 whose least and
# greatest value are known; a Real is an image of float32 or double. Images of numbers come as Ruby Arrays (of rows, for two
# dimensions).
require_relative "onnx"
require_relative "../targets/loop_kernels"

module UopGen
  module Vision
    INT32_MIN = -(2**31)
    INT32_END = 2**31
    TYPE = { float32: Onnx::FLOAT, float64: Onnx::DOUBLE }.freeze

    def self.f32(x) = [x].pack("e").unpack1("e")

    # [values, dims] of a number or nested Arrays
    def self.array(v)
      dims = []
      x = v
      while x.is_a?(Array)
        dims << x.size
        x = x.first
      end
      [dims.empty? ? [v] : v.flatten, dims]
    end

    def self.reshape(flat, dims) = dims.size <= 1 ? flat : flat.each_slice(dims[1..].inject(1, :*)).map { |s| reshape(s, dims[1..]) }

    class Val
      attr_accessor :h, :w, :lo, :hi, :u8, :i32, :long

      def initialize(h, w, lo = 0, hi = 255, u8: nil, i32: nil, long: false)
        @h, @w, @lo, @hi, @u8, @i32, @long = h, w, lo.to_i, hi.to_i, u8, i32, long
      end

      def size = [h, w]
    end

    class Ints
      attr_reader :prefix, :nodes
      attr_accessor :count

      def initialize(prefix = "")
        @prefix, @nodes, @inits, @done, @count = prefix, [], {}, {}, 0
      end

      # --- nodes

      # value: a number or nested Arrays; dims: of flat values
      def const(value, dtype = :int32, dims: nil)
        flat, own = Vision.array(value)
        dims ||= own
        key = [dtype, dims, flat.pack(Onnx::PACK.fetch(dtype))]
        (@inits[key] ||= Onnx.tensor("#{prefix}c#{@inits.size}", flat, dtype, dims)).name
      end

      def op(op, *ins, **attrs)
        key = [op, ins, attrs.sort_by { |k, _| k.to_s }] # the same again is the same value
        @done[key] ||= begin
          @count += 1
          name = "#{prefix}n#{@count}"
          @nodes << Onnx.node(op, ins, [name], **attrs)
          name
        end
      end

      # The nodes and initializers, with these images as the uint8 values `names`.
      def finish(vals, names)
        made = @nodes.to_h { |n| [n.outputs[0], n] }
        new = {}
        vals.zip(names) do |v, name|
          got = byte(v)
          made = @nodes.to_h { |n| [n.outputs[0], n] }
          if made.key?(got) && !new.key?(got)
            new[got] = name
          else
            @nodes << Onnx.node("Identity", [got], [name])
          end
        end
        @nodes.each do |n|
          n.inputs.map! { |i| new.fetch(i, i) }
          n.outputs.map! { |o| new.fetch(o, o) }
        end
        [@nodes, @inits.values]
      end

      # --- values

      def image(name, size) = Val.new(size[0], size[1], u8: name)

      # An image of one value.
      def flat(h, w, value)
        Val.new(h, w, value, value,
                u8: op("ConstantOfShape", const([1, 1, h, w], :int64), value: Onnx.typed_tensor("v", [value], :uint8, [1])))
      end

      # An image whose rows have one value each.
      def striped(values, w)
        return flat(values.size, w, values[0]) if values.uniq.size == 1

        column = const(values, :uint8, dims: [1, 1, values.size, 1])
        Val.new(values.size, w, values.min, values.max, u8: op("Expand", column, const([1, 1, values.size, w], :int64)))
      end

      def int(v) = v.i32 ||= op("Cast", v.u8, to: Onnx::INT32)

      def byte(v)
        return v.u8 if v.u8
        raise "not a byte: #{v.lo}..#{v.hi}" unless v.lo >= 0 && v.hi <= 255

        v.u8 = op("Cast", v.i32, to: Onnx::UINT8)
      end

      # The same in int64: what is made of it may leave int32.
      def long(v) = v.long ? v : Val.new(v.h, v.w, v.lo, v.hi, i32: op("Cast", int(v), to: Onnx::INT64), long: true)

      def short(v)
        return v unless v.long
        raise "leaves int32" unless v.lo >= INT32_MIN && v.hi < INT32_END

        Val.new(v.h, v.w, v.lo, v.hi, i32: op("Cast", v.i32, to: Onnx::INT32))
      end

      # ins: names, or images and numbers, which are brought to one type.
      def make(like, lo, hi, what, *ins, long: false)
        if ins.any? { |i| !i.is_a?(String) }
          long = ins.any? { |i| i.is_a?(Val) && i.long }
          ins = ins.map do |i|
            case i
            when String then i
            when Val then int(long ? self.long(i) : i)
            else const(i, long ? :int64 : :int32)
            end
          end
        end
        bits = long ? 63 : 31
        raise RangeLeft, "#{what} has the range #{lo}..#{hi}" if lo < -(2**bits) || hi >= 2**bits

        Val.new(like.h, like.w, lo, hi, i32: op(what, *ins), long: long)
      end

      def add(a, b)
        return b == 0 ? a : make(a, a.lo + b, a.hi + b, "Add", a, b) unless b.is_a?(Val)
        raise Error, "planes of #{a.size} and #{b.size}" unless a.size == b.size

        make(a, a.lo + b.lo, a.hi + b.hi, "Add", a, b)
      end

      def sub(a, b) = make(a, a.lo - b.hi, a.hi - b.lo, "Sub", a, b)

      # A row of `bins` numbers: how many pixels of the image `index` have each of them (ONNX ScatterElements, adding).
      def counts(index, bins)
        raise "bins" unless index.lo >= 0 && index.hi < bins && !index.long

        n = index.h * index.w
        at = op("Reshape", op("Cast", int(index), to: Onnx::INT64), const([1, 1, 1, -1], :int64))
        zero, one = [0, 1].map { |v| Onnx.typed_tensor("v", [v], :int32, [1]) }
        got = op("ScatterElements", op("ConstantOfShape", const([1, 1, 1, bins], :int64), value: zero), at,
                 op("ConstantOfShape", const([1, 1, 1, n], :int64), value: one), axis: 3, reduction: "add")
        Val.new(1, bins, 0, n, i32: got)
      end

      # The running sum along the rows (axis 3) or down the columns (2). before: of the places before a pixel, not with it.
      def cumsum(a, axis, before: false)
        n = a.size[axis - 2]
        lo, hi = [a.lo, 0].min * n, [a.hi, 0].max * n
        raise RangeLeft, "CumSum has the range #{lo}..#{hi}" if a.long || lo < INT32_MIN || hi >= INT32_END

        got = op("CumSum", int(a), const(axis, :int64), exclusive: before ? 1 : 0)
        Val.new(a.h, a.w, lo, hi, i32: got)
      end

      # What goes along the rows (axis 3) or down the columns (2): r = v at the first place, then
      # r = v + table[(r before - v + 65536) // 16]. An ONNX Scan whose body host_image knows.
      def recur(v, axis, table)
        raise "recur" unless [2, 3].include?(axis) && v.lo >= 0 && v.hi <= 65_535 && table.size == 8192

        lo, hi = [0, v.lo + table.min].max, [65_535, v.hi + table.max].min
        x, n = int(v), v.size[3 - axis] # n: the places of the state
        @count += 1
        name = "#{prefix}s#{@count}"
        shaped = ->(what, dims) { Onnx.value("#{name}_#{what}", Onnx::INT32, dims) }
        node = ->(what, ins, out) { Onnx.node(what, ins.map { |i| "#{name}_#{i}" }, ["#{name}_#{out}"]) }
        inits = [["zero", [0], []], ["bias", [65_536], []], ["step", [16], []], ["table", table, [table.size]]]
                .map { |what, values, dims| Onnx.tensor("#{name}_#{what}", values, :int32, dims) }
        body = Onnx.graph([node.("Less", %w[r zero], "first"), node.("Sub", %w[r x], "d"), node.("Add", %w[d bias], "e"),
                           node.("Div", %w[e step], "i"), node.("Gather", %w[table i], "t"), node.("Add", %w[x t], "f"),
                           node.("Where", %w[first x f], "new"), node.("Identity", %w[new], "out")],
                          name, [shaped.("r", [1, 1, n]), shaped.("x", [1, 1, n])],
                          [shaped.("new", [1, 1, n]), shaped.("out", [1, 1, n])], inits)
        out = "#{prefix}n#{@count}"
        @nodes << Onnx.node("Scan", [const(Array.new(n, -1), :int32, dims: [1, 1, n]), x], ["#{out}_last", out], body: body,
                            num_scan_inputs: 1, scan_input_axes: [axis], scan_output_axes: [axis])
        Val.new(v.h, v.w, lo, hi, i32: out)
      end

      # The pixels where cand is 1 that are connected to one where seed is 1 and cand is 1, through sides (eight: and corners).
      # An ONNX Loop whose body host_image knows (targets/loop_kernels.rb).
      def reach(seed, cand, eight)
        raise "reach" unless seed.size == cand.size && [seed, cand].all? { |v| v.lo >= 0 && v.hi <= 1 }

        @count += 1
        name = "#{prefix}s#{@count}"
        held = op("Min", int(seed), int(cand))
        yes = op("Equal", const(0), const(0))
        body = LoopKernels.reach(name, int(cand), eight, *cand.size)
        out = "#{prefix}n#{@count += 1}"
        @nodes << Onnx.node("Loop", ["", yes, held], [out], body: body)
        Val.new(seed.h, seed.w, 0, 1, i32: out)
      end

      # The lines that estdif interpolates, from the lines around them: [prev, next, prev2, next2, prev3, next3], images of
      # the same size. params: rslope, redge, ecost, mcost, dcost, interp. An ONNX Scan whose body host_image knows.
      def estdif(lines, params)
        h, w = lines[0].size
        raise "estdif" unless lines.all? { |v| v.size == [h, w] && v.lo >= 0 && v.hi <= 255 }

        @count += 1
        name = "#{prefix}s#{@count}"
        body = LoopKernels.estdif(name, lines.map { |v| int(v) }, h, w, params)
        out = "#{prefix}n#{@count += 1}"
        start = const(Array.new(h, 0), :int32, dims: [1, 1, h, 1])
        xs = const((0...w).to_a, :int32, dims: [1, 1, 1, w])
        @nodes << Onnx.node("Scan", [start, xs], ["#{out}_last", out], body: body, num_scan_inputs: 1, scan_input_axes: [3],
                            scan_output_axes: [3])
        Val.new(h, w, 0, 255, i32: out)
      end

      def float_body(what, dims) = Onnx.value(what, Onnx::FLOAT, dims)

      # r = u at the first place, then r = u + a * r along the rows (axis 3) or down the columns (2), or backwards (back), in
      # float32 rounded in that order. u, a: Reals, a from 0 to below 1 and 0 at the first place.
      def lrec(u, a, axis, back: false)
        raise "lrec" unless [2, 3].include?(axis) && u.dtype == :float32 && a.dtype == :float32 && a.lo >= 0 && a.hi < 1

        n = [u.w, u.h][axis - 2]
        @count += 1
        name = "#{prefix}s#{@count}"
        node = ->(what, ins, out) { Onnx.node(what, ins.map { |i| "#{name}_#{i}" }, ["#{name}_#{out}"]) }
        state = [1, 1, n]
        body = Onnx.graph([node.("Mul", %w[a r], "m"), node.("Add", %w[u m], "new"), node.("Identity", %w[new], "out")],
                          name, %w[r u a].map { |i| float_body("#{name}_#{i}", state) },
                          %w[new out].map { |i| float_body("#{name}_#{i}", state) })
        out = "#{prefix}n#{@count}"
        way = [back ? 1 : 0]
        @nodes << Onnx.node("Scan", [const(Array.new(n, 0.0), :float32, dims: state), u.name, a.name], ["#{out}_last", out],
                            body: body, num_scan_inputs: 2, scan_input_axes: [axis, axis], scan_input_directions: way * 2,
                            scan_output_axes: [axis], scan_output_directions: way)
        Real.new(self, u.h, u.w, out, u.lo >= 0 ? u.lo : -1e30, [u.hi, 0].max / (1 - a.hi) * 1.01)
      end

      # vf_dblur.c's recursion over the rows s: a Scan over the rows whose body is a Scan along a row.
      def dblur_rows(s, first, b0, b1, q, c, xback, yback)
        raise "dblur_rows" unless first.h == 1 && first.w == s.w && s.dtype == :float32

        w = s.w
        @count += 1
        name = "#{prefix}s#{@count}"
        node = lambda do |what, ins, out, **attrs|
          Onnx.node(what, ins.map { |i| "#{name}_#{i}" }, ["#{name}_#{out}"], **attrs)
        end
        start_at = xback ? w - 1 : 0
        shift = (0...w).map { |x| x == start_at ? w + x : x + (xback ? 1 : -1) }
        inits = [["b0", [b0], :float32, []], ["b1", [b1], :float32, []], ["q", [q], :float32, []], ["c", [c], :float32, []],
                 ["shift", shift, :int64, [w]], ["at", [start_at], :int64, []]]
                .map { |what, values, dtype, dims| Onnx.tensor("#{name}_#{what}", values, dtype, dims) }
        inner = Onnx.graph([node.("Mul", %w[q f_], "h"), node.("Add", %w[h Bx], "g"), node.("Add", %w[Ax g], "f"),
                            node.("Identity", %w[f], "fo")],
                           "#{name}_in", %w[f_ Ax Bx].map { |i| float_body("#{name}_#{i}", [1, 1]) },
                           %w[f fo].map { |i| float_body("#{name}_#{i}", [1, 1]) })
        xb = [xback ? 1 : 0] * 2
        body = Onnx.graph(
          [node.("Mul", %w[b0 s], "m0"), node.("Mul", %w[b1 p], "m1"), node.("Add", %w[m0 m1], "A"),
           node.("Concat", %w[p s], "both", axis: 2), node.("Gather", %w[both shift], "left", axis: 2), node.("Mul", %w[c left], "B"),
           node.("Gather", %w[s at], "start", axis: 2),
           Onnx.node("Scan", ["#{name}_start", "#{name}_A", "#{name}_B"], ["#{name}_end", "#{name}_row"], body: inner,
                     num_scan_inputs: 2, scan_input_axes: [2, 2], scan_input_directions: xb, scan_output_axes: [2],
                     scan_output_directions: [xb[0]]),
           node.("Identity", %w[row], "out")],
          name, %w[p s].map { |i| float_body("#{name}_#{i}", [1, 1, w]) },
          %w[row out].map { |i| float_body("#{name}_#{i}", [1, 1, w]) }, inits)
        out = "#{prefix}n#{@count}"
        start = op("Reshape", first.name, const([1, 1, w], :int64))
        yb = [yback ? 1 : 0]
        @nodes << Onnx.node("Scan", [start, s.name], ["#{out}_last", out], body: body, num_scan_inputs: 1, scan_input_axes: [2],
                            scan_input_directions: yb, scan_output_axes: [2], scan_output_directions: yb)
        Real.new(self, s.h, w, out, -1e30, 1e30)
      end

      def mul(a, k)
        if k.is_a?(Val)
          ends = [a.lo, a.hi].product([k.lo, k.hi]).map { |x, y| x * y }
          return make(a, ends.min, ends.max, "Mul", a, k)
        end
        return a if k == 1

        make(a, [a.lo * k, a.hi * k].min, [a.lo * k, a.hi * k].max, "Mul", a, k)
      end

      # The sum of weight * image over [image, weight], and a number.
      def sum(terms, plus = 0)
        s = nil
        terms.each do |v, k|
          next if k == 0

          t = mul(v, k.to_i)
          s = s ? add(s, t) : t
        end
        unless s
          v = terms[0][0]
          s = make(v, 0, 0, "Mul", v, 0)
        end
        add(s, plus)
      end

      # Rounded down. Div rounds to 0, so a negative dividend is moved up first and the quotient back down.
      def div(a, k)
        return a if k == 1

        up = a.lo < 0 ? -a.lo.div(k) : 0
        a = add(a, up * k)
        add(make(a, a.lo.div(k), a.hi.div(k), "Div", a, k), -up)
      end

      def shr(a, s) = div(a, 1 << s)

      def clamp(a, lo = 0, hi = 255)
        a = make(a, [a.lo, hi].min, hi, "Min", a, hi) if a.hi > hi
        a = make(a, lo, [a.hi, lo].max, "Max", a, lo) if a.lo < lo
        a
      end

      def max(a, b) = make(a, [a.lo, b.lo].max, [a.hi, b.hi].max, "Max", a, b)

      def min(a, b) = make(a, [a.lo, b.lo].min, [a.hi, b.hi].min, "Min", a, b)

      def ends(v) = v.is_a?(Val) ? [v.lo, v.hi] : [v, v]

      # yes where `a op b` (Equal, Greater; b may be a number), else no (an image or a number).
      def where(op, a, b, yes, no)
        e = [ends(yes), ends(no)]
        make(a, e.map(&:first).min, e.map(&:last).max, "Where", test(op, a, b), yes, no)
      end

      def test(what, a, b)
        long = a.long || (b.is_a?(Val) && b.long)
        a, b = [a, b].map { |x| x.is_a?(Val) ? int(long ? self.long(x) : x) : const(x, long ? :int64 : :int32) }
        op(what, a, b)
      end

      # yes where a > b, else no: Reals or numbers a and b, images yes and no.
      def above(a, b, yes, no)
        kind = [a, b].find { |v| v.is_a?(Real) }.dtype
        x, y = [a, b].map { |v| v.is_a?(Real) ? v.name : const(v, kind) }
        e = [ends(yes), ends(no)]
        like = [yes, no, a, b].find { |v| v.is_a?(Val) || v.is_a?(Real) }
        make(like, e.map(&:first).min, e.map(&:last).max, "Where", op("Greater", x, y), yes, no)
      end

      # values[a], for a table of numbers.
      def table(values, a)
        raise "table" unless a.lo >= 0 && a.hi < values.size

        seen = values[a.lo..a.hi]
        make(a, seen.min, seen.max, "Gather", const(values), int(a))
      end

      # values[a] as a Real, for a table of float32 or double.
      def real_table(values, a, dtype = :float32)
        values = values.map { |v| dtype == :float32 ? Vision.f32(v) : v.to_f }
        raise "table" unless a.lo >= 0 && a.hi < values.size

        seen = values[a.lo..a.hi]
        Real.new(self, a.h, a.w, op("Gather", const(values, dtype), int(a)), seen.min, seen.max, dtype)
      end

      # The Real yes where a > b, else the Real no; one of a and b, and of yes and no, may be a number.
      def real_above(a, b, yes, no)
        kind = [a, b].find { |v| v.is_a?(Real) }.dtype
        x, y = [a, b].map { |v| v.is_a?(Real) ? v.name : const(v, kind) }
        like = yes.is_a?(Real) ? yes : no
        yes, no = [yes, no].map { |v| v.is_a?(Real) ? v : Real.new(self, like.h, like.w, const(v, like.dtype), v, v, like.dtype) }
        like.made(op("Where", op("Greater", x, y), yes.name, no.name), [yes.lo, no.lo].min, [yes.hi, no.hi].max)
      end

      # The Real yes where `a op b` for images or numbers of integers, else the Real no.
      def real_where(what, a, b, yes, no)
        Real.new(self, yes.h, yes.w, op("Where", test(what, a, b), yes.name, no.name), [yes.lo, no.lo].min, [yes.hi, no.hi].max,
                 yes.dtype)
      end

      # --- places

      # An image of given numbers [H, W] (an Array of rows): a row or a column of numbers if that is all they are.
      def plane(values)
        lo, hi = values.map(&:min).min, values.map(&:max).max
        return cols(values[0], values.size) if values.all? { |r| r == values[0] }
        return rows(values.map { |r| r[0] }, values[0].size) if values.all? { |r| r.all?(r[0]) }

        h, w = values.size, values[0].size
        flat = values.flatten
        if hi - lo < 256 # a byte for each
          return add(Val.new(h, w, 0, hi - lo, u8: const(flat.map { |v| v - lo }, :uint8, dims: [1, 1, h, w])), lo)
        end

        Val.new(h, w, lo, hi, i32: const(flat, :int32, dims: [1, 1, h, w]))
      end

      # An image of given float32 or doubles [H, W].
      def real_plane(values, dtype = :float32)
        h, w = values.size, values[0].size
        flat = values.flatten
        flat = flat.map { |v| Vision.f32(v) } if dtype == :float32
        Real.new(self, h, w, const(flat, dtype, dims: [1, 1, h, w]), flat.min, flat.max, dtype)
      end

      def spread(values, shape, h, w, dtype)
        values = values.map { |v| Vision.f32(v) } if dtype == :float32
        got = op("Expand", const(values, dtype, dims: shape), const([1, 1, h, w], :int64))
        [got, values.min, values.max]
      end

      # An image whose rows have one number each.
      def rows(values, w)
        got, lo, hi = spread(values, [1, 1, values.size, 1], values.size, w, :int32)
        Val.new(values.size, w, lo, hi, i32: got)
      end

      # An image whose columns have one number each.
      def cols(values, h)
        got, lo, hi = spread(values, [1, 1, 1, values.size], h, values.size, :int32)
        Val.new(h, values.size, lo, hi, i32: got)
      end

      def real_rows(values, w, dtype = :float64)
        got, lo, hi = spread(values, [1, 1, values.size, 1], values.size, w, dtype)
        Real.new(self, values.size, w, got, lo, hi, dtype)
      end

      def real_cols(values, h, dtype = :float64)
        got, lo, hi = spread(values, [1, 1, 1, values.size], h, values.size, dtype)
        Real.new(self, h, values.size, got, lo, hi, dtype)
      end

      # The pixels of a in the rows y and columns x, images of numbers inside of it.
      def at(a, y, x)
        raise "outside" unless y.lo >= 0 && y.hi < a.h && x.lo >= 0 && x.hi < a.w

        taken(a, add(mul(short(y), a.w), short(x)))
      end

      # The pixels of a at places that are counted along its rows.
      def taken(a, index)
        raise "outside" unless index.lo >= 0 && index.hi < a.h * a.w && !a.long

        got = op("Gather", op("Reshape", a.u8 || a.i32, const([-1], :int64)), int(short(index)), axis: 0)
        Val.new(index.h, index.w, a.lo, a.hi, **{ (a.u8 ? :u8 : :i32) => got })
      end

      # a / b rounded down, for images a >= 0 and b > 0. most: what it can be at most.
      def over(a, b, most = nil)
        return div(a, b.lo) if b.lo == b.hi
        raise "over" unless a.lo >= 0 && b.lo > 0

        most ||= a.hi.div(b.lo)
        q = (real(a) / real(b)).min(most)
        q = Val.new(a.h, a.w, 0, most, i32: op("Cast", q.name, to: Onnx::INT32))
        if a.hi > 2**24 || b.hi > 2**16 || most > 255 # else no quotient is so near below a whole number that it is rounded to it
          raise "over: #{most}" unless most < 2**21

          rest = sub(a, mul(q, b)) # from -b to 2 * b
          q = add(q, sub(where("Greater", b, rest, 0, 1), where("Greater", mul(rest, -1), 0, 1, 0)))
          q = clamp(q, 0, most)
        end
        q
      end

      # --- rows and columns: axis 2 or 3

      # These rows or columns of an image or a Real. index: an Array or a Range
      def pick(a, axis, index)
        if a.is_a?(Real)
          v = pick(Val.new(a.h, a.w, i32: a.name), axis, index)
          return Real.new(self, v.h, v.w, v.i32, a.lo, a.hi, a.dtype)
        end
        index = index.map(&:to_i)
        n = a.size[axis - 2]
        return a if index.size == n && index.each_with_index.all? { |v, i| v == i }
        raise "outside" unless index.min >= 0 && index.max < n

        steps = index.each_cons(2).map { |x, y| y - x }.uniq
        x = a.u8 || a.i32
        got = if steps.size <= 1 && (steps.first || 1) > 0
                step = steps.first || 1
                op("Slice", x, *[index[0], index[-1] + 1, axis, step].map { |v| const([v], :int64) })
              else
                op("Gather", x, const(index, :int64), axis: axis)
              end
        h, w = axis == 2 ? [index.size, a.w] : [a.h, index.size]
        Val.new(h, w, a.lo, a.hi, **{ (a.u8 ? :u8 : :i32) => got })
      end

      # For each row (axis 2) or column (axis 3) i of the result, the sum of weights[i][j] * a[at[i][j]], and a number.
      # each: every product is divided by 2^each, rounded down, before it is added.
      def fir(a, axis, at, weights, plus = 0, each = 0)
        last = a.size[axis - 2] - 1
        at = at.map { |r| r.map { |i| i.clamp(0, last) } }
        least = weights.map { |r| r.map { |w| [w * a.lo, w * a.hi].min } }
        most = weights.map { |r| r.map { |w| [w * a.lo, w * a.hi].max } }
        low = least.map { |r| r.map { |v| v >> each } }
        high = most.map { |r| r.map { |v| v >> each } }
        lo = low.map(&:sum).min + plus
        hi = high.map(&:sum).max + plus
        s = nil
        at[0].size.times do |j|
          w = weights.map { |r| r[j] }
          next if w.all?(0)

          t = pick(a, axis, at.map { |r| r[j] })
          if w.all?(w[0])
            t = mul(t, w[0])
          else
            k = const(w, :int32, dims: axis == 2 ? [1, 1, w.size, 1] : [1, 1, 1, w.size])
            t = make(t, least.map { |r| r[j] }.min, most.map { |r| r[j] }.max, "Mul", int(t), k)
          end
          t = shr(t, each) if each > 0
          if s # what each row sums to is known better than from the ranges of the products
            t = make(t, low.map { |r| r[0, j + 1].sum }.min, high.map { |r| r[0, j + 1].sum }.max, "Add", int(s), int(t))
          end
          s = t
        end
        s = add(s, plus)
        s.lo, s.hi = [s.lo, lo].max, [s.hi, hi].min
        s
      end

      # a above b.
      def stack(a, b)
        Val.new(a.h + b.h, a.w, [a.lo, b.lo].min, [a.hi, b.hi].max, u8: op("Concat", byte(a), byte(b), axis: 2))
      end

      # Images from left to right.
      def beside(*vals)
        return vals[0] if vals.size == 1

        Val.new(vals[0].h, vals.sum(&:w), vals.map(&:lo).min, vals.map(&:hi).max,
                u8: op("Concat", *vals.map { |v| byte(v) }, axis: 3))
      end

      # --- float32

      # The image as a Real.
      def real(v, dtype = :float32) = Real.new(self, v.h, v.w, op("Cast", int(v), to: TYPE[dtype]), v.lo, v.hi, dtype)
    end

    # An image of float32 or double with its least and greatest value: + - * / with images and numbers, each rounded once, as in C.
    # Where Python writes `number - real`, write `real.rsub(number)`; `number * real` also works (coerce).
    class Real
      attr_reader :g, :h, :w, :name, :lo, :hi, :dtype

      def initialize(g, h, w, name, lo, hi, dtype = :float32)
        @g, @h, @w, @name, @dtype = g, h, w, name, dtype
        @lo, @hi = [lo, hi].map { |v| dtype == :float32 ? Vision.f32(v) : v.to_f }
        raise RangeLeft, "a float that may be infinite" unless @lo.finite? && @hi.finite?
      end

      def made(name, lo, hi, dtype = nil) = Real.new(g, h, w, name, lo, hi, dtype || self.dtype)

      # op on numbers is the block: rounding keeps the order, so the rounded ends are the ends of what is rounded
      def with(op, b, swap = false)
        b = Real.new(g, h, w, g.const(b, dtype), b, b, dtype) unless b.is_a?(Real)
        raise "types differ" unless dtype == b.dtype

        x, y = swap ? [b, self] : [self, b]
        ends = [x.lo, x.hi].product([y.lo, y.hi]).map { |p, q| yield p, q }
        made(g.op(op, x.name, y.name), ends.min, ends.max)
      end

      def +(b) = with("Add", b) { |x, y| x + y }
      def *(b) = with("Mul", b) { |x, y| x * y }
      def -(b) = with("Sub", b) { |x, y| x - y }
      def rsub(b) = with("Sub", b, true) { |x, y| x - y }

      def /(b)
        raise ZeroDivisionError, "a divisor that may be 0" if b.is_a?(Real) ? b.lo <= 0 && 0 <= b.hi : b == 0

        with("Div", b) { |x, y| x / y }
      end

      # number + real, number * real
      def coerce(n) = [Left.new(self), n]

      Left = Struct.new(:real) do
        def +(n) = real + n
        def *(n) = real * n
        def -(n) = real.rsub(n)
      end

      def min(b) = with("Min", b) { |x, y| [x, y].min }
      def max(b) = with("Max", b) { |x, y| [x, y].max }
      def clip(lo, hi) = max(lo).min(hi)

      # Rounded to float32, or the same as a double.
      def to(dtype) = dtype == self.dtype ? self : made(g.op("Cast", name, to: TYPE[dtype]), lo, hi, dtype)

      def floor = made(g.op("Floor", name), lo.floor, hi.floor)

      # (int) of it, towards 0; in int64 if that is needed.
      def int
        a, b = lo.to_i, hi.to_i
        long = a < INT32_MIN || b >= INT32_END
        raise "leaves int64" unless a >= -(2**63) && b < 2**63

        Val.new(h, w, a, b, i32: g.op("Cast", name, to: long ? Onnx::INT64 : Onnx::INT32), long: long)
      end

      # The nearest whole number, halves to the even one.
      def lrint = made(g.op("Round", name), lo.round(half: :even), hi.round(half: :even)).int

      def square
        most = [lo**2, hi**2].max
        made(g.op("Mul", name, name), lo <= 0 && 0 <= hi ? 0 : [lo**2, hi**2].min, most)
      end

      def sqrt
        raise "sqrt" unless lo >= 0

        made(g.op("Sqrt", name), lo**0.5, hi**0.5)
      end

      # What av_clip_uint8 of it is: towards 0, and cut to 0..255.
      def byte
        a = clip(0, 255)
        Val.new(h, w, a.lo.to_i, a.hi.to_i, i32: g.op("Cast", a.name, to: Onnx::INT32))
      end

      # lrintf of a number below 2^22, of either sign.
      def round
        raise "round" unless -(2**22) < lo && hi < 2**22

        a = self + 1.5 * 2.0**23 - 1.5 * 2.0**23
        Val.new(h, w, lo.round(half: :even), hi.round(half: :even), i32: g.op("Cast", a.name, to: Onnx::INT32))
      end

      # lrintf, halves to even, cut to 0..255: above 2^23 a float has no fraction.
      def nearest = (clip(0, 255) + 2.0**23 - 2.0**23).byte
    end
  end
end
