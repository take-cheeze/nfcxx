# frozen_string_literal: true
# uint8 image graphs (what scripts/uopgen/vision lowers filters to) as one C program for the host. docs/notes/uop-host-image.md
#
# The ONNX nodes become expressions over loads of a plane, with the row and the column of each load as a function of the pixel's:
#
#   - Gather, Slice, Reshape and Concat only change those functions, so the strips and halos an ONNX runtime needs are gone;
#   - a kernel that is a product is two passes; a rescaling is a product and a shift, found by a search and checked on every sum;
#   - every value has the range of what it can be, and gets the narrowest type that holds it;
#   - a sum over pixels at uneven distances, which resizing is, is a permutation and a product of pairs for each block of a row;
#   - a value that is read once is part of its reader's loop; others keep the few rows their readers still need, so a chain of
#     filters runs a row at a time in the L1 cache. The rows are divided among threads;
#   - a pixel at a computed place, which a rotation reads, is a load of a plane that is kept whole;
#   - rows that are made one above the other and read in turns (two fields) are made in the order in which they are read.
#
# Almost everything is integers, so the program's result is the model's, not an approximation. Floats are float32 or double with
# one rounding for each operation, as in ONNX: the C compiler must not contract them (scripts/uopgen/vision/host.rb has the flags).
# What is not known here is refused.
require_relative "onnx_graph"
require_relative "loop_kernels"

module UopGen
  module HostImage
    OM = OnnxModel
    class Error < ArgumentError; end

    # An expression. op: load (stage, rows, cols), keep (its argument, which others may have too: a variable of the loop), const, coef (a number for each row or column), table (an Array),
    # at (the pixel of a whole stage at a computed place) and arithmetic; lo..hi: the values it can have; each: [axis, least, greatest], the same
    # for each row or column; wide: a double
    class Expr
      attr_reader :op, :args, :arg, :lo, :hi, :each, :wide

      def initialize(op, args, arg, lo, hi, each = nil, wide: false)
        @op, @args, @arg, @lo, @hi, @each, @wide = op, args, arg, lo, hi, each, wide
      end

      # the same of others
      def with(args) = Expr.new(@op, args, @arg, @lo, @hi, wide: @wide)

      def leaves(kind, out = [], seen = {}.compare_by_identity)
        return out if op == :keep && (seen[self] || !(seen[self] = true))

        args.each { |a| a.leaves(kind, out, seen) } # a table may be read at what another has
        out << self if op == kind
        out
      end

      def loads = leaves(:load)
      def coefs = leaves(:coef)
      def ats = leaves(:at)

      def table? = leaves(:table).any?
    end

    # rows, cols: for each row and column of the reader the one that is read
    Load = Struct.new(:stage, :rows, :cols)
    Coef = Struct.new(:axis, :list, :wide) # axis: 2, a number for each row; 3, for each column. wide: of double

    # A plane that is computed. kind: input, given (the numbers of src), rows (expr), transpose (of src), along or down (the running sum
    # of src along its rows or down its columns; before: of those before a pixel, not with it). full: it is kept whole, not a few rows of it;
    # flat: and without gaps between the rows.
    # Of rows, in place of expr: stack, Stages one above the other, or [part, its row] for each row in at; beside, Stages next to each other; pack, the Expr of
    # each colour of [1, H, W, C]; fir, a Fir. All of them have w numbers in a row
    class Stage
      attr_accessor :id, :kind, :expr, :src, :h, :w, :lo, :hi, :full, :ring, :out, :stack, :at, :beside, :pack, :fir, :wide, :flat, :before, :table, :also

      def initialize(id, kind, h, w, expr: nil, src: nil, stack: nil, beside: nil, pack: nil, fir: nil, lo: 0, hi: 255)
        @id, @kind, @h, @w, @expr, @src, @stack, @beside, @pack, @fir = id, kind, h, w, expr, src, stack, beside, pack, fir
        @lo, @hi = expr ? [expr.lo, expr.hi] : [lo, hi]
        @wide = [expr, fir&.load, *pack].compact.any?(&:wide)
        @full = kind != :rows
        @ring = 1
        @at = stack.each_with_index.flat_map { |x, i| Array.new(x.h) { |y| [i, y] } } if stack
      end

      # to be what p is
      def become(p)
        @expr, @fir, @stack, @at, @beside, @pack = p.expr, p.fir, p.stack, p.at, p.beside, p.pack
      end

      def exprs = (stack || beside)&.flat_map(&:exprs) || pack || [expr || fir&.load].compact
      def type = HostImage.type(lo, hi, wide)
      def there? = %i[input given].include?(kind)
    end

    # Column x is the sum of coefs[j][x] * the pixel at cols[j][x], and bias, >> shift, cut to lo..hi. load: the row that is read.
    # coefs nil: the pixel at cols[0][x]
    Fir = Struct.new(:load, :cols, :coefs, :bias, :shift, :lo, :hi)

    # A tensor of the graph: [1, c, n, w] with its c * n rows one after the other, or of any shape if it is one constant (h nil).
    # planes: the values of the colours, of [1, C, H, W]; packed: the same for [1, H, W, C]; flat: [H, W] of a plane as one row;
    # long: of int64
    Value = Struct.new(:shape, :expr, :float, :planes, :packed, :flat, :long) do
      def initialize(*a, flat: nil, long: false) = super(*a, *[nil] * (5 - a.size), flat, long)

      def rows = shape[1] * shape[2]
      def cols = shape[3]
    end

    MAX_RING = 64
    TYPES = [["uint8_t", 0, 255], ["int8_t", -128, 127], ["uint16_t", 0, 65_535], ["int16_t", -32_768, 32_767],
             ["int32_t", -2**31, 2**31 - 1], ["int64_t", -2**63, 2**63 - 1]].freeze
    BYTES = { "uint8_t" => 1, "int8_t" => 1, "uint16_t" => 2, "int16_t" => 2, "int32_t" => 4, "int64_t" => 8, "float" => 4, "double" => 8 }.freeze
    PACK = { "uint8_t" => "C*", "int8_t" => "c*", "uint16_t" => "S*", "int16_t" => "s*", "int32_t" => "l*", "int64_t" => "q*", "float" => "f*", "double" => "d*" }.freeze

    module_function

    # the bounds of a float are Floats
    def type(lo, hi, wide = false) = lo.is_a?(Float) ? (wide ? "double" : "float") : (TYPES.find { |_, a, b| a <= lo && hi <= b } or raise Error, "a value outside of 64 bits").first

    # --- expressions, with their ranges

    def const(v, wide = false) = Expr.new(:const, [], v, v, v, wide: wide)
    def load(stage, rows, cols) = Expr.new(:load, [], Load.new(stage, rows, cols), stage.lo, stage.hi, wide: stage.wide)

    def coef(axis, list, wide = false)
      return const(list[0], wide) if list.uniq.size == 1

      Expr.new(:coef, [], Coef.new(axis, list, wide), list.min, list.max, list[0].is_a?(Float) ? nil : [axis, list, list], wide: wide)
    end

    def table(values, a, wide = false)
      seen = values[a.lo..a.hi]
      Expr.new(:table, [a], values, seen.min, seen.max, wide: wide)
    end

    def apply(op, x, y = nil, z = nil)
      case op
      when :add then x + y
      when :sub then x - y
      when :mul then x * y
      when :min then x < y ? x : y
      when :max then x > y ? x : y
      when :and then x & y
      when :or then x | y
      when :xor then x ^ y
      when :shr then x >> y
      when :div then x / y
      when :mulh then (x * y) >> 16
      when :eq then x == y ? 1 : 0
      when :gt then x > y ? 1 : 0
      when :sel then x.zero? ? z : y
      # Of float32. In double precision and then rounded once more, one operation answers what it does in float32
      when :fadd then f32(x + y)
      when :fsub then f32(x - y)
      when :fmul then f32(x * y)
      when :fdiv then f32(x / y)
      when :fsqrt then f32(Math.sqrt(x))
      when :fmin then x < y ? x : y
      when :fmax then x > y ? x : y
      when :float then f32(x.to_f)
      when :trunc then x.truncate
      else raise Error, "no value of #{op}"
      end
    end

    def alu(op, *a)
      return const(apply(op, *a.map(&:arg))) if a.all? { |x| x.op == :const }

      x, y, z = a
      if (e = simpler(op, x, y))
        return e
      end

      y = const(31) if op == :shr && y.arg > 31 && x.lo >= -2**31 && x.hi < 2**31 # the same, and C has no shift of 32 bits by more
      a = [x, y] if op == :shr
      each = along(op, x, y)
      lo, hi = case op
               when :add then [x.lo + y.lo, x.hi + y.hi]
               when :sub then [spread?(x, y) ? 0 : x.lo - y.hi, x.hi - y.lo]
               when :mul then x.equal?(y) ? (x.lo.positive? || x.hi.negative? ? [x.lo**2, x.hi**2].minmax : [0, [x.lo**2, x.hi**2].max]) : [x.lo * y.lo, x.lo * y.hi, x.hi * y.lo, x.hi * y.hi].minmax
               when :min, :max then [apply(op, x.lo, y.lo), apply(op, x.hi, y.hi)]
               when :shr then [x.lo >> y.arg, x.hi >> y.arg]
               when :div then [x.lo / y.arg, x.hi / y.arg]
               when :mulh then [x.lo * y.lo, x.lo * y.hi, x.hi * y.lo, x.hi * y.hi].minmax.map { |v| v >> 16 }
               when :gt, :eq then [0, 1]
               when :sel then [[y.lo, z.lo].min, [y.hi, z.hi].max]
               when :and, :or, :xor
                 raise Error, "bits of a negative number" if x.lo.negative? || y.lo.negative?

                 [0, (1 << [x.hi, y.hi].max.bit_length) - 1]
               end
      lo = [lo, 0].max if op == :max && (minus?(x, y) || minus?(y, x))
      return x if op == :min && x.hi <= y.lo || op == :max && x.lo >= y.hi
      return y if op == :min && y.hi <= x.lo || op == :max && y.lo >= x.hi

      lo, hi = [lo, each[1].min].max, [hi, each[2].max].min if each
      Expr.new(op, a, nil, lo, hi, each)
    end

    def constant?(e) = e.op == :const
    def float?(e) = e.lo.is_a?(Float)
    def f32(x) = [x].pack("e").unpack1("e")

    # Of float32 or double. Rounding keeps the order, so the rounded ends are the ends of what is rounded
    def float(op, *a)
      x, y = a
      wide = op == :double || (op != :float && x.wide)
      raise Error, "floats of different types" if y && y.wide != x.wide
      # Every value is finite, and nothing tells one zero from the other
      if %i[fadd fmul].include?(op)
        x, y = y, x if constant?(x)
        return y if op == :fmul && constant?(y) && y.arg.zero?
        return x if constant?(y) && y.arg == (op == :fmul ? 1 : 0)
      end
      ends = ->(&f) { [x.lo, x.hi].product([y.lo, y.hi]).map { |p, q| f.(p, q) }.minmax }
      lo, hi = case op
               when :fadd then [x.lo + y.lo, x.hi + y.hi]
               when :fsub then [x.lo - y.hi, x.hi - y.lo]
               when :fmul then x.equal?(y) ? [x.lo.positive? || x.hi.negative? ? [x.lo**2, x.hi**2].min : 0.0, [x.lo**2, x.hi**2].max] : ends.call { |p, q| p * q }
               when :fdiv
                 raise Error, "a division by what may be 0" unless y.lo.positive? || y.hi.negative?

                 ends.call { |p, q| p / q }
               when :fsqrt
                 raise Error, "the root of what may be negative" if x.lo.negative?

                 [Math.sqrt(x.lo), Math.sqrt(x.hi)]
               when :fmin then [[x.lo, y.lo].min, [x.hi, y.hi].min]
               when :fmax then [[x.lo, y.lo].max, [x.hi, y.hi].max]
               when :float, :double then [x.lo.to_f, x.hi.to_f]
               when :ffloor then [x.lo.floor.to_f, x.hi.floor.to_f]
               when :fround then [x.lo.round(half: :even).to_f, x.hi.round(half: :even).to_f]
               when :trunc
                 (v = whole(x)) and return v
                 return Expr.new(op, a, nil, x.lo.truncate, x.hi.truncate)
               end
      lo, hi = f32(lo), f32(hi) unless wide
      raise Error, "a float that may be infinite" unless lo.finite? && hi.finite?

      a.all? { |e| constant?(e) } ? const(lo, wide) : Expr.new(op, a, nil, lo, hi, wide: wide)
    end

    # The integer that the float E is, where E is an integer that the float holds exactly, clamped by whole numbers: then the
    # loop computes no floats, and its lanes can be narrower than 32 bits. nil otherwise
    def whole(e)
      case e.op
      when :float, :double
        v = e.args[0]
        limit = e.wide ? 2**53 : 2**24
        v if !float?(v) && v.lo >= -limit && v.hi <= limit
      when :fmin, :fmax
        c, x = e.args.partition { |y| constant?(y) }
        return unless c.size == 1 && x.size == 1 && c[0].arg == c[0].arg.floor && c[0].arg.abs < 2**31 && (v = whole(x[0]))

        alu(e.op == :fmin ? :min : :max, v, const(c[0].arg.to_i))
      end
    end

    # The same with fewer operations, or nil. A division that rounds down is written as (x + k * n) / n - k in ONNX
    def simpler(op, x, y)
      return alu(op, y, x) if %i[add mul eq].include?(op) && constant?(x) && !constant?(y)
      return alu(:mulh, x.args[0], x.args[1]) if op == :shr && y.arg == 16 && x.op == :mul && x.args.all? { |a| a.lo >= -32_768 && a.hi <= 32_767 }

      if op == :sub && y.op == :mul && constant?(y.args[1]) && (q = y.args[0]).op == :shr && same?(q.args[0], x) && y.args[1].arg == 1 << q.args[1].arg
        return Expr.new(:and, [x, const(y.args[1].arg - 1)], nil, 0, y.args[1].arg - 1)
      end
      return alu(:and, x, y) if op == :mul && bit?(x) && bit?(y)
      return nil unless constant?(y)

      case op
      when :eq then x if y.arg == 1 && bit?(x)
      when :sub then alu(:add, x, const(-y.arg)) if x.op != :max && !x.table?
      when :mul then x if y.arg == 1
      when :shr, :div
        x if y.arg == (op == :shr ? 0 : 1)
      when :add
        if y.arg.zero? then x
        elsif x.op == :add && constant?(x.args[1]) then alu(:add, x.args[0], const(x.args[1].arg + y.arg))
        elsif x.op == :shr && x.args[0].op == :add && constant?(c = x.args[0].args[1]) && (d = c.arg + (y.arg << x.args[1].arg)).abs < c.arg.abs
          alu(:shr, alu(:add, x.args[0].args[0], const(d)), x.args[1])
        end
      end
    end

    def bit?(e) = !float?(e) && e.lo >= 0 && e.hi <= 1 && !constant?(e)

    # the least and the greatest value for each row or column, where the numbers of one are in it
    def along(op, x, y)
      axis, = x.each || y&.each
      return nil if axis.nil? || !%i[add sub mul mulh shr].include?(op) || [x, y].any? { |e| e.each && e.each[0] != axis }

      n = (x.each || y.each)[1].size
      (a, b), (c, d) = [x, y].map { |e| e.each ? e.each[1..] : [[e.lo] * n, [e.hi] * n] }
      ends = Array.new(n) do |i|
        case op
        when :add then [a[i] + c[i], b[i] + d[i]]
        when :sub then [a[i] - d[i], b[i] - c[i]]
        when :shr then [a[i] >> c[i], b[i] >> c[i]]
        else
          v = [a[i] * c[i], a[i] * d[i], b[i] * c[i], b[i] * d[i]].minmax
          op == :mul ? v : v.map { |p| p >> 16 }
        end
      end
      [axis, ends.map(&:first), ends.map(&:last)]
    end

    # x is the greater and y the lesser of the same two
    def spread?(x, y) = x.op == :max && y.op == :min && x.args.zip(y.args).all? { |a, b| same?(a, b) }

    # y is -x
    def minus?(x, y) = y.op == :mul && [y.args, y.args.reverse].any? { |a, b| b.op == :const && b.arg == -1 && same?(a, x) }

    def same?(a, b)
      return true if a.equal?(b)
      return a.arg.stage.equal?(b.arg.stage) && a.arg.rows == b.arg.rows && a.arg.cols == b.arg.cols if a.op == :load && b.op == :load

      a.op == b.op && a.arg == b.arg && a.args.size == b.args.size && a.args.zip(b.args).all? { |c, d| same?(c, d) }
    end

    def eval_at(e, v)
      case e.op
      when :load then v
      when :const then e.arg
      when :table then e.arg[eval_at(e.args[0], v)]
      else apply(e.op, *e.args.map { |a| eval_at(a, v) })
      end
    end

    # f on each load, for the same expression elsewhere; g on each coef
    def map_loads(e, g = nil, &f)
      return f.call(e) if e.op == :load
      return g ? g.call(e) : e if e.op == :coef
      return e if e.op == :const

      e.with(e.args.map { |a| map_loads(a, g, &f) })
    end

    # its type, or the signed one if that holds it
    def signed(s) = s.type == "uint16_t" && s.hi <= 32_767 ? "int16_t" : s.type

    Dot = Struct.new(:terms, :bias, :shift, :lo, :hi)

    # The whole of a stage as a sum of loads times numbers in 32 bits, shifted and cut, or nil
    def dot(s)
      return nil unless (e = s.expr) && %w[uint8_t int16_t].include?(signed(s)) && !float?(e)

      lo, hi, shift, bias, terms = -32_768, 32_767, 0, 0, {}
      while e.op == :keep || (%i[min max shr].include?(e.op) && constant?(e.args[1]))
        case e.op
        when :shr
          shift += e.args[1].arg
        when :min, :max # what is cut before the shift is cut as well behind it; what is cut later has the last word
          n = (e.args[1].arg >> shift).clamp(lo, hi)
          e.op == :min ? hi = n : lo = n
        end
        e = e.args[0]
      end
      return nil if e.lo < -2**31 || e.hi >= 2**31 || (e.lo >= -32_768 && e.hi <= 65_535)

      steps = 0 # what is kept is there once for each time it is used
      add = lambda do |x, k|
        next false if (steps += 1) > 200

        case x.op
        when :const then bias += x.arg * k
        when :keep then add.(x.args[0], k)
        when :add then add.(x.args[0], k) && add.(x.args[1], k)
        when :sub then add.(x.args[0], k) && add.(x.args[1], -k)
        when :mul then constant?(x.args[1]) && add.(x.args[0], k * x.args[1].arg)
        when :load
          at = [x.arg.stage, x.arg.rows, x.arg.cols]
          terms[at] = [x, (terms[at]&.last || 0) + k]
          %w[uint8_t int16_t].include?(signed(x.arg.stage))
        end
      end
      return nil unless add.(e, 1) && !terms.empty? && shift < 32 && bias.abs < 2**31 && terms.values.all? { |_, k| k.between?(-32_768, 32_767) }

      Dot.new(terms.values, bias, shift, lo, hi)
    end

    # e with other loads and coefs, where what is kept stays one
    def rebuild(e, seen = {}.compare_by_identity, &f)
      seen[e] ||= case e.op
                  when :load, :coef then f.call(e)
                  when :const then e
                  else e.with(e.args.map { |a| rebuild(a, seen, &f) })
                  end
    end

    # what loads that are a pixel for each number are in memory: every step-th from first on, or nil
    def stride(cols)
      return 1 if cols.size < 2

      d = cols[1] - cols[0]
      d if d != 0 && d.abs <= 4 && cols.each_cons(2).all? { |a, b| b - a == d }
    end

    # a table of a pixel, with what is around it, is one table
    def fold(e)
      return e unless e.table? && !float?(e) && e.coefs.empty? && e.ats.empty? && e.hi <= 255 && e.lo >= 0

      l = e.loads
      return e unless l.uniq { |x| [x.arg.stage, x.arg.rows, x.arg.cols] }.size == 1 && !float?(l[0]) && l[0].lo >= 0 && l[0].hi <= 255

      t = Array.new(256) { |v| v.between?(l[0].lo, l[0].hi) ? eval_at(e, v) : 0 }
      (l[0].lo..l[0].hi).all? { |v| t[v] == v } ? l[0] : table(t, l[0])
    end

    # An expression for f on lo..hi of t, where f goes up and is about slope * t and some constant, cut to 0..255:
    # a shift, a product of 16 bits and its upper half, or the same in more bits
    def rescale(t, slope, f)
      lo, hi = t.lo, t.hi
      want = (lo..hi).map(&f)
      if lo.negative? # what gives the least pixel anyway need not be told apart
        cut = lo + want.rindex(want[0])
        t = alu(:sub, alu(:max, t, const(cut)), const(cut)) if cut > lo
        t = alu(:sub, t, const(lo)) if cut == lo
        want = want[(cut - lo)..]
      else
        want = Array.new(lo, want[0]) + want
      end
      n = want.size - 1
      first, last = want[0], want[-1]
      pick = nil
      0.upto(40) do |s|
        m = (slope * (1 << s)).round
        next if m.zero?

        b0, b1 = nil, nil
        want.each_with_index do |q, x|
          a = (q << s) - x * m
          b0 = a if (b0.nil? || a > b0) && q > first
          b1 = a + (1 << s) - 1 if (b1.nil? || a + (1 << s) - 1 < b1) && q < last
        end
        # below the first and above the last step the cut does it; a function without steps is a constant
        b0 ||= -(n * m)
        b1 ||= 255 << s
        next if b0 > b1

        # the constant nearest to 0 that may be had
        ways = []
        b = b0.positive? ? b0 : (b1.negative? ? b1 : 0)
        ways << [m == 1 ? 0 : 1, :plain, m, b, s] if n * m + b.abs < 65_536
        if s >= 16 && m < 65_536
          c = -(-b0).div(m)
          ways << [2, :high, m, c, s] if c * m <= b1 && c >= 0 && n + c < 65_536
        end
        ways << [9, :plain, m, b, s] if n * m + b.abs < 2**31
        way = ways.min_by(&:first)
        pick = way if way && (pick.nil? || way[0] < pick[0])
        break if pick && (pick[0] < 2 || (s > 24 && pick[0] == 2) || s > 30)
      end
      return nil unless pick

      _, kind, m, b, s = pick
      r = if kind == :plain
            t = alu(:mul, t, const(m)) unless m == 1
            t = alu(:add, t, const(b)) unless b.zero?
            s.zero? ? t : alu(:shr, t, const(s))
          else
            t = alu(:add, t, const(b)) unless b.zero?
            h = Expr.new(:high, [t], m, (t.lo * m) >> 16, (t.hi * m) >> 16)
            s == 16 ? h : alu(:shr, h, const(s - 16))
          end
      r = alu(:max, r, const(first)) if r.lo < first
      r = alu(:min, r, const(last)) if r.hi > last
      check = ->(x) { v = kind == :plain ? (x * m + b) >> s : ((x + b) * m) >> s; v < first ? first : (v > last ? last : v) }
      want.each_with_index { |q, x| raise Error, "a wrong integer form" unless check.(x) == q }
      r
    end

    # The same for (t * g + bias) * scale with the scale 1 / 2^s, where halves go to the even neighbour, or what is above fails
    def ties_to_even(t, g, bias, scale, zero, want)
      s = scale.denominator.bit_length - 1
      raise Error, "no integer form for a rescaling" unless scale.numerator == 1 && scale.denominator == 1 << s && s.positive?

      t = alu(:mul, t, const(g)) unless g == 1
      t = alu(:add, t, const(bias)) unless bias.zero?
      odd = Expr.new(:and, [alu(:shr, t, const(s)), const(1)], nil, 0, 1)
      r = alu(:shr, alu(:add, alu(:add, t, const((1 << (s - 1)) - 1)), odd), const(s))
      r = alu(:add, r, const(zero)) unless zero.zero?
      (t.lo..t.hi).each do |v|
        next unless ((v - bias) % g).zero?

        x = ((v + (1 << (s - 1)) - 1 + (v >> s & 1)) >> s) + zero
        raise Error, "a wrong integer form" unless x.clamp(0, 255) == want.((v - bias) / g)
      end
      alu(:min, alu(:max, r, const(0)), const(255))
    end

    # --- the graph

    # Reads an OnnxModel::Graph into stages
    class Reader
      attr_reader :stages, :inputs, :outputs

      def initialize(graph)
        @g = graph
        @constants = OnnxGraph::Constants.new(graph)
        @uses = OnnxGraph.uses(graph)
        @stages, @inputs, @values, @planes = [], [], {}, {}
        graph.inputs.each do |v|
          packed = row_of_colours?(v) || (!plane?(v.dims) && colours?(v.dims))
          raise Error, "the input #{v.name} is no uint8 image [1, 1, H, W] or [1, H, W, 3 or 4]" unless v.dtype == OM::UINT8 && (plane?(v.dims) || packed)

          h, w, c = packed ? v.dims[1, 3] : v.dims[2, 2]
          @inputs << add(:input, h, w * (c || 1))
          (@packed ||= []) << @inputs[-1] if c
          @values[v.name] = c ? Value.new(v.dims, nil, nil, nil, unpacked(@inputs[-1], c)) : Value.new(v.dims, whole(@inputs[-1]))
        end
        graph.nodes.each { |n| node(n) }
        @outputs = graph.outputs.map { |v| output(v.name) }
      end

      private

      def plane?(d) = d.size == 4 && d.all?(Integer) && d[0] == 1 && d[1] == 1 && d.min.positive?

      def colours?(d) = d.size == 4 && d.all?(Integer) && d[0] == 1 && d[1] > 1 && d[3].between?(3, 4)

      # One row of colours, [1, 1, W, 3 or 4], has the shape of a plane of 3 or 4 columns: it is the one that its readers
      # take apart as colours
      def row_of_colours?(v)
        d = v.dims
        return false unless plane?(d) && d[3].between?(3, 4)

        readers = @g.nodes.select { |n| n.inputs.include?(v.name) }
        !readers.empty? && readers.all? { |n| n.op_type == "Transpose" && n["perm"] == [0, 3, 1, 2] }
      end

      def unpacked(stage, n)
        Array.new(n) { |c| Value.new([1, 1, stage.h, stage.w / n], HostImage.load(stage, (0...stage.h).to_a, (c...stage.w).step(n).to_a)) }
      end

      def add(kind, h, w, **more)
        @stages << Stage.new(@stages.size, kind, h, w, **more)
        @stages[-1]
      end

      def whole(stage) = HostImage.load(stage, (0...stage.h).to_a, (0...stage.w).to_a)

      # the value as a plane that is computed, not as a formula
      def staged(v)
        image(v)
        return packed?(v.expr) ? Value.new(v.shape, line(v.expr), long: v.long) : v if v.expr.op == :load

        Value.new(v.shape, whole(plane_of(v.expr, v.rows, v.cols)), long: v.long)
      end

      # rows_of for a reader of the whole plane, made once for all of them: a rotation reads it at four places
      def plane_of(e, h, w)
        @made ||= {}.compare_by_identity
        s = @made[e]
        return s if s && s.h == h && s.w == w && @stages.any? { |x| x.equal?(s) }

        @made[e] = rows_of(e, h, w)
      end

      # one colour of an image of three
      def packed?(load) = @packed&.include?(load.arg.stage)

      def image(v) = v.expr || raise(Error, "a colour image where a plane is needed")

      # A load of pixels that are next to each other in memory. Others are brought together first, once for all their readers;
      # so are the rows that several rows of the result read
      def line(l)
        a = l.arg
        return l if HostImage.stride(a.cols)&.abs == 1 || (a.cols.each_cons(2).count { |x, y| (y - x).abs != 1 } * 8 < a.cols.size)

        rows = a.rows.uniq
        from = HostImage.load(a.stage, rows, a.cols)
        turns = (2..4).find { |n| (a.cols.size % n).zero? && a.cols.each_slice(n).to_a.transpose.all? { |c| c.size > 1 && HostImage.stride(c) == 1 } }
        how = if HostImage.stride(a.cols) then { expr: from }
              elsif turns # parts of a row in turns, however far apart
                { pack: a.cols.each_slice(turns).to_a.transpose.map { |c| HostImage.load(a.stage, rows, c) }, lo: l.lo, hi: l.hi }
              else { fir: Fir.new(from, [a.cols]), lo: l.lo, hi: l.hi }
              end
        s = @planes[[a.stage.id, rows, a.cols]] ||= add(:rows, rows.size, a.cols.size, **how)
        at = rows.each_with_index.to_h
        HostImage.load(s, a.rows.map { |r| at[r] }, (0...a.cols.size).to_a)
      end

      # The sums over pixels at uneven distances in e become stages; the other pixels at such places are brought together
      def lines(e)
        return HostImage.stride(e.arg.cols) ? e : line(e) if e.op == :load
        return e if e.op == :const || e.op == :coef || e.loads.empty?
        return resampled(e) || e.with(e.args.map { |a| lines(a) }) if !HostImage.float?(e) && e.coefs.any? { |c| c.arg.axis == 3 }

        e.with(e.args.map { |a| lines(a) })
      end

      # e as a load of a Fir: min and max around a shift of a sum of products
      def resampled(e)
        x, lo, hi, shift, bias = e, -2**31, 2**31 - 1, 0, 0
        while %i[min max].include?(x.op) && x.args[1].op == :const
          x.op == :min ? hi = [hi, x.args[1].arg].min : lo = [lo, x.args[1].arg].max
          return nil if x.op == :max && x.args[1].arg > hi

          x = x.args[0]
        end
        x, shift = x.args[0], x.args[1].arg if x.op == :shr
        terms, todo = [], [x]
        while (t = todo.shift)
          case t.op
          when :add then todo.concat(t.args)
          when :const then bias += t.arg
          when :load then terms << [t, 1]
          when :mul
            return nil unless t.args[0].op == :load && %i[const coef].include?(t.args[1].op) && (t.args[1].op == :const || t.args[1].arg.axis == 3)

            terms << [t.args[0], t.args[1].op == :const ? t.args[1].arg : t.args[1].arg.list]
          else return nil
          end
        end
        l = terms[0][0]
        n = l.arg.cols.size
        coefs = terms.map { |_, k| k.is_a?(Array) ? k : [k] * n }
        return nil unless terms.all? { |t, _| t.arg.stage == l.arg.stage && t.arg.rows == l.arg.rows } && coefs.all? { |k| k.min >= -32_768 && k.max <= 32_767 } &&
                          l.lo >= -32_768 && l.hi <= 32_767

        order = terms.each_index.sort_by { |i| terms[i][0].arg.cols[n / 2] }
        s = add(:rows, l.arg.rows.size, n, lo: e.lo, hi: e.hi,
                                            fir: Fir.new(l, order.map { |i| terms[i][0].arg.cols }, order.map { |i| coefs[i] }, bias, shift, lo, hi))
        whole(s)
      end

      # A stage for e. Tables have a loop of their own, over a row as it is in memory
      def rows_of(e, h, w, take: true)
        e = lines(split(HostImage.fold(e), h, w, true))
        return e.arg.stage if take && e.op == :load && e.arg.stage.fir && !e.arg.stage.full && e.arg.stage.equal?(@stages[-1]) && e.arg.rows == (0...h).to_a && e.arg.cols == (0...w).to_a

        cols = e.loads.map { |l| l.arg.cols }.uniq
        if cols.size > 1 && cols.all? { |c| c[w / 2] < c[w / 2 - 1] }
          # a window over a mirrored image: the loop is fast from left to right, and mirroring the row costs little
          turned = ->(c) { c.arg.axis == 2 ? c : HostImage.coef(3, c.arg.list.reverse, c.wide) }
          back = HostImage.map_loads(e, turned) { |l| HostImage.load(l.arg.stage, l.arg.rows, l.arg.cols.reverse) }
          e = HostImage.load(add(:rows, h, w, expr: back), (0...h).to_a, (0...w).to_a.reverse)
        end
        add(:rows, h, w, expr: e)
      end

      def split(e, h, w, root = false)
        return e if %i[load const coef].include?(e.op)

        a = e.args.map { |x| split(x, h, w) }
        if e.op == :table && !HostImage.float?(e) && e.lo >= 0 && e.hi <= 255 && a[0].hi <= 255
          x = a[0]
          plain = x.op == :load && x.arg.cols == (x.arg.cols[0]...x.arg.cols[0] + w).to_a && BYTES[x.arg.stage.type] == 1
          a[0] = whole(add(:rows, h, w, expr: x)) unless plain
          e = Expr.new(:table, a, e.arg, e.lo, e.hi)
          return root ? e : whole(add(:rows, h, w, expr: e))
        end
        e.with(a)
      end

      def output(name)
        v = value(name)
        return packed(name, v) if v.packed

        raise Error, "the output #{name} is no image" unless v.shape.size == 4 && plane?(v.shape) && !v.float && v.expr

        raise Error, "the output #{name} is not uint8" unless v.expr.lo >= 0 && v.expr.hi <= 255 && uint8?(name)

        s = v.expr.op == :load && v.expr.arg.stage
        mine = s && s.kind != :input && s.kind != :given && s.out.nil? && @uses[name] == 1 && v.expr.arg.rows == (0...s.h).to_a &&
               v.expr.arg.cols == (0...s.w).to_a && !read?(s)
        s = rows_of(v.expr, v.rows, v.cols) unless mine
        s.full = true
        s.out = @out_count = (@out_count || -1) + 1
        s
      end

      def packed(name, v)
        es = v.packed.map do |c|
          # with tables, or weights for the row, each plane first: gcc makes slow code of a loop that also mixes them
          apart = c.expr.table? || c.expr.coefs.any?
          apart ? whole(rows_of(c.expr, c.rows, c.cols)) : lines(split(HostImage.fold(c.expr), c.rows, c.cols))
        end
        raise Error, "the output #{name} is not uint8" unless es.all? { |e| e.lo >= 0 && e.hi <= 255 } && uint8?(name)

        s = add(:rows, v.shape[1], v.shape[2] * v.shape[3], pack: es)
        s.full = true
        s.out = @out_count = (@out_count || -1) + 1
        s
      end

      def uint8?(name) = (o = @g.outputs.find { |x| x.name == name }) && o.dtype == OM::UINT8

      def read?(stage)
        @stages.any? { |s| s.src == stage || s.also&.include?(stage) || s.exprs.any? { |e| e.loads.any? { |l| l.arg.stage == stage } || e.ats.any? { |a| a.arg == stage } } }
      end

      def value(name)
        @values[name] ||= begin
          c = @constants[name] or raise Error, "no value #{name}"
          wide = c.dtype == OM::DOUBLE
          raise Error, "the constant #{name} is no number" unless c.data.all? { |x| x.is_a?(Integer) || x.finite? }

          long = c.dtype == OM::INT64
          if c.data.size == 1 then Value.new(c.dims, HostImage.const(c.data[0], wide), long: long)
          elsif c.dims.size == 4 && (axis = [2, 3].find { |a| c.dims[a] == c.data.size }) then Value.new(c.dims, HostImage.coef(axis, c.data, wide), long: long)
          elsif c.dims.size == 4 && plane?(c.dims)
            s = add(:given, *c.dims[2, 2], src: c.data, lo: c.data.min, hi: c.data.max)
            s.wide = wide
            Value.new(c.dims, whole(s), long: long)
          else raise Error, "the constant #{name} is no number, row or column"
          end
        end
      end

      def list(name) = (@constants[name] or raise Error, "#{name} is not a constant").data

      # a value that others read too is computed once
      def node(n)
        return if @constants.key?(n.outputs[0])
        raise Error, "the operator #{n.domain}::#{n.op_type}" unless n.domain.empty? && respond_to?("on_#{n.op_type}", true)

        v = send("on_#{n.op_type}", n)
        n.outputs.zip(v.is_a?(Array) ? v : [v]) do |name, x|
          x = staged(x) if @uses[name] > 1 && !x.float && x.expr && !cheap?(x.expr) && x.shape.size == 4
          @values[name] = x
        end
      end

      # less work to do again than to keep: up to two operations on a pixel and numbers
      def cheap?(e, most = 2)
        e.args.empty? || (most.positive? && !e.table? && e.op != :at && e.args[1..].all? { |a| a.op == :const } && cheap?(e.args[0], most - 1))
      end

      # rows and columns through an expression's loads
      def moved(v, shape, rows: nil, cols: nil)
        there = lambda do |c|
          index = c.arg.axis == 2 ? rows : cols
          index ? HostImage.coef(c.arg.axis, index.map { |i| c.arg.list[i] }, c.wide) : c
        end
        Value.new(shape, HostImage.map_loads(v.expr, there) do |l|
          a = l.arg
          HostImage.load(a.stage, rows ? rows.map { |r| a.rows[r] } : a.rows, cols ? cols.map { |c| a.cols[c] } : a.cols)
        end, long: v.long)
      end

      def pick(n, v, axis, index)
        s = v.shape.dup
        raise Error, "#{n.op_type} of the axis #{axis} of #{s}" unless axis == 3 || (axis == 2 && s[1] == 1)

        size = s[axis]
        index = index.map { |i| i.negative? ? i + size : i }
        raise Error, "#{n.op_type} reads past the edge" unless index.all? { |i| i.between?(0, size - 1) }

        # a row that is read more than once, by overlapping strips, is computed once
        v = staged(v) if image(v).op != :load && (index.uniq.size < index.size || v.expr.coefs.any?)
        v = Value.new(v.shape, line(v.expr), long: v.long) if v.expr.op == :load && packed?(v.expr)
        s[axis] = index.size
        moved(v, s, (axis == 2 ? :rows : :cols) => index)
      end

      def on_Gather(n)
        axis = n["axis"] || 0
        if axis.zero? && (c = @constants[n.inputs[0]])
          at = value(n.inputs[1])
          raise Error, "a table of the shape #{c.dims}" unless c.dims.size == 1 && (c.data.all?(Integer) || c.data.all?(Float))
          raise Error, "a table's index is outside of it" unless at.expr.lo >= 0 && at.expr.hi < c.data.size && c.data.size <= 1 << 19

          return Value.new(at.shape, HostImage.table(c.data, at.expr, c.dtype == OM::DOUBLE))
        end
        return at(value(n.inputs[0]), value(n.inputs[1])) if axis.zero? && value(n.inputs[0]).flat

        i = @constants[n.inputs[1]] or raise Error, "Gather with computed indices"
        raise Error, "Gather's indices of the shape #{i.dims}" unless i.dims.size == 1

        pick(n, value(n.inputs[0]), axis % 4, i.data)
      end

      # The pixels of a plane whose places are computed. It is kept whole, and a colour of a packed image is read where it is
      def at(v, index)
        h, w = v.flat
        raise Error, "places that are no image, or outside of the plane" unless index.shape.size == 4 && image(index).lo >= 0 && index.expr.hi < h * w

        l = v.expr.op == :load ? v.expr.arg : nil
        step = l && (w == 1 ? l.stage.w : HostImage.stride(l.cols))
        i = index.expr
        if step&.positive? && step * w == l.stage.w && l.cols[0] < step && l.rows == (0...l.stage.h).to_a
          s = l.stage
          i = HostImage.alu(:add, HostImage.alu(:mul, i, HostImage.const(step)), HostImage.const(l.cols[0])) unless step == 1
        else
          s = plane_of(v.expr, h, w)
        end
        s.full = s.flat = true
        Value.new(index.shape, Expr.new(:at, [i], s, s.lo, s.hi, wide: s.wide))
      end

      def on_Slice(n)
        v = value(n.inputs[0])
        starts, ends = list(n.inputs[1]), list(n.inputs[2])
        axes = n.inputs[3].to_s.empty? ? (0...starts.size).to_a : list(n.inputs[3])
        steps = n.inputs[4].to_s.empty? ? [1] * starts.size : list(n.inputs[4])
        axes.each_with_index do |a, k|
          a %= 4
          size = v.shape[a]
          raise Error, "Slice with the step #{steps[k]}" unless steps[k].positive?

          from, to = [starts[k], ends[k]].map { |x| (x.negative? ? x + size : x).clamp(0, size) }
          raise Error, "an empty Slice" unless from < to

          v = pick(n, v, a, (from...to).step(steps[k]).to_a) unless from.zero? && to == size && steps[k] == 1
        end
        v
      end

      def on_Reshape(n)
        v = value(n.inputs[0])
        s = list(n.inputs[1]).dup
        return Value.new([v.rows * v.cols], v.expr, flat: [v.rows, v.cols]) if [[-1], [v.rows * v.cols]].include?(s) && v.expr && v.shape.size == 4
        # all pixels in one row, for ScatterElements
        return Value.new([1, 1, 1, v.rows * v.cols], v.expr, flat: [v.rows, v.cols], long: v.long) if s[0, 3] == [1, 1, 1] && [-1, v.rows * v.cols].include?(s[3]) && v.expr && v.shape.size == 4

        # one row as the state of a Scan over rows
        return Value.new(s, v.expr) if s == [1, 1, v.shape[3]] && v.shape.size == 4 && v.shape[1] * v.shape[2] == 1 && v.expr

        ok = s.size == 4 && s.all?(&:positive?) && s[0] == 1 && s[3] == v.shape[3] && s[1] * s[2] == v.rows
        raise Error, "Reshape of #{v.shape} to #{s}" unless ok

        Value.new(s, v.expr, long: v.long)
      end

      # planes of [1, C, H, W]
      def on_Split(n)
        v = value(n.inputs[0])
        ok = v.planes && n["axis"] == 1 && n.outputs.size == v.planes.size && (n.inputs[1].to_s.empty? || list(n.inputs[1]).all?(1))
        raise Error, "Split of #{v.shape}" unless ok

        v.planes
      end

      def on_ConstantOfShape(n)
        fill = n["value"] ? OnnxGraph.const(n["value"]).data[0] : 0
        raise Error, "ConstantOfShape of #{fill}" unless fill.is_a?(Integer)

        Value.new(list(n.inputs[0]), HostImage.const(fill))
      end

      # of a column or a row to an image
      def on_Expand(n)
        v = value(n.inputs[0])
        s = list(n.inputs[1])
        ok = s.size == 4 && s[0, 2] == [1, 1] && v.expr && (v.expr.op == :const || (v.expr.op == :coef && s[v.expr.arg.axis] == v.shape[v.expr.arg.axis]))
        raise Error, "Expand of #{v.shape} to #{s}" unless ok

        Value.new(s, v.expr, long: v.long)
      end

      # The stages of images that are parts of one
      def parts(vs)
        vs.map do |v|
          s = rows_of(v.expr, v.rows, v.cols, take: !shared?(v))
          @stages.delete_if { |x| x.equal?(s) }
          s
        end
      end

      # Whether what v reads is read by others too, so that it cannot become a part of its own
      def shared?(v)
        v.expr.op == :load &&
          (read?(v.expr.arg.stage) || @values.sum { |name, x| x && (x.equal?(v) || x.expr == v.expr) ? @uses[name] : 0 } > 1)
      end

      def beside(vs)
        parts = parts(vs)
        raise Error, "images of different types next to each other" unless parts.map(&:type).uniq.size == 1 && parts.none?(&:wide)

        s = add(:rows, vs[0].rows, vs.sum(&:cols), beside: parts, lo: parts.map(&:lo).min, hi: parts.map(&:hi).max)
        Value.new([1, 1, s.h, s.w], whole(s))
      end

      # One image above the other
      def above(vs)
        raise Error, "Concat of #{vs.map(&:shape)}" unless vs.all? { |v| image(v) && plane?(v.shape) } && vs.map { |v| v.shape[3] }.uniq.size == 1

        parts = parts(vs)
        s = add(:rows, vs.sum(&:rows), vs[0].cols, stack: parts, lo: parts.map(&:lo).min, hi: parts.map(&:hi).max)
        Value.new([1, 1, s.h, s.w], whole(s))
      end

      def on_Concat(n)
        vs = n.inputs.map { |i| value(i) }
        return above(vs) if n["axis"] % 4 == 2
        if n["axis"] % 4 == 1 && vs.all? { |v| v.expr && plane?(v.shape) } && vs.map(&:shape).uniq.size == 1
          return Value.new([1, vs.size, *vs[0].shape[2, 2]], nil, nil, vs)
        end

        raise Error, "Concat of #{vs.map(&:shape)}" unless n["axis"] % 4 == 3 && vs.map { |v| v.shape[0, 3] }.uniq.size == 1
        return beside(vs) if vs.all? { |v| image(v) && plane?(v.shape) } && !(vs.all? { |v| v.expr.op == :load } && vs.map { |v| [v.expr.arg.stage, v.expr.arg.rows] }.uniq.size == 1)

        vs = vs.map { |v| staged(v) }
        a = vs.map { |v| v.expr.arg }
        raise Error, "Concat of different images" unless a.all? { |x| x.stage == a[0].stage && x.rows == a[0].rows }

        cols = a.flat_map(&:cols)
        Value.new([*vs[0].shape[0, 3], cols.size], HostImage.load(a[0].stage, a[0].rows, cols))
      end

      def on_Transpose(n)
        v = value(n.inputs[0])
        return Value.new(v.shape.values_at(0, 3, 1, 2), nil, nil, v.packed) if v.packed && n["perm"] == [0, 3, 1, 2]
        return Value.new(v.shape.values_at(0, 2, 3, 1), nil, nil, nil, v.planes) if v.planes && n["perm"] == [0, 2, 3, 1]

        raise Error, "Transpose with perm #{n["perm"]} of #{v.shape}" unless n["perm"] == [0, 1, 3, 2] && v.shape[1] == 1

        v = staged(v)
        l = v.expr.arg
        s = l.stage
        # of a part, or of a mirrored image: the plane first
        s = add(:rows, v.rows, v.cols, expr: v.expr) unless l.rows == (0...s.h).to_a && l.cols == (0...s.w).to_a
        s = add(:rows, v.rows, v.cols, expr: whole(s)) if BYTES[s.type] != 1
        s.full = true
        Value.new([1, 1, v.cols, v.rows], whole(add(:transpose, v.cols, v.rows, src: s, lo: s.lo, hi: s.hi)))
      end

      def join(op, vs)
        vs.each { |v| raise Error, "arithmetic on floats" if v.float || !image(v) || v.flat }
        both = (op == :sel ? vs[1..] : vs).map { |v| HostImage.float?(v.expr) }
        raise Error, "floats with integers" if both.uniq.size > 1
        shape = vs.map(&:shape).max_by { |s| [s.reduce(1, :*), s.size] } # (of one element: not the rank of a number)
        fits = ->(v) { v.expr.op == :const || (v.expr.op == :coef && [2, 3].all? { |a| v.shape[a] == (a == v.expr.arg.axis ? shape[a] : 1) }) }
        vs.each { |v| raise Error, "#{v.shape} with #{shape}" unless v.shape == shape || fits.(v) }
        es = vs.map(&:expr)
        return Value.new(shape, HostImage.alu(op, *es), long: (op == :sel ? vs[1..] : vs).any?(&:long)) unless both[0]
        raise Error, "floats of different types" unless es.last(2).map(&:wide).uniq.size == 1
        return Value.new(shape, Expr.new(op, es, nil, 0, 1)) if %i[gt eq].include?(op)
        return Value.new(shape, Expr.new(op, es, nil, [es[1].lo, es[2].lo].min, [es[1].hi, es[2].hi].max, wide: es[1].wide)) if op == :sel

        Value.new(shape, HostImage.float(:"f#{op}", *es))
      end

      # ONNX's CumSum of an int32 plane, along its rows (axis 3) or down its columns (2): a stage of its own, over a whole one
      def on_CumSum(n)
        v = value(n.inputs[0])
        a = list(n.inputs[1])
        axis = a.size == 1 && a[0] % 4
        ok = [2, 3].include?(axis) && v.shape.size == 4 && plane?(v.shape) && !v.float && !v.long && image(v) && !v.flat && !HostImage.float?(v.expr)
        raise Error, "CumSum of another kind" unless ok && (n["reverse"] || 0).zero?

        h, w = v.shape[2, 2]
        size = axis == 3 ? w : h
        lo, hi = [v.expr.lo, 0].min * size, [v.expr.hi, 0].max * size
        raise Error, "a sum outside of int32" unless lo >= -2**31 && hi < 2**31

        l = v.expr.op == :load && v.expr.arg
        s = l && [l.stage.h, l.stage.w] == [h, w] && l.rows == (0...h).to_a && l.cols == (0...w).to_a ? l.stage : rows_of(v.expr, h, w)
        s.full = true
        sums = add(axis == 3 ? :along : :down, h, w, src: s, lo: lo, hi: hi)
        sums.before = !(n["exclusive"] || 0).zero?
        Value.new(v.shape, whole(sums))
      end

      # The one ONNX Scan that there is (Ints.recur): along the rows (axis 3) or down the columns (2), r = x at the first
      # place, then r = x + table[(r before - x + 65536) / 16], x and r in 0 to 65535. The state is -1 before the first place
      def on_Scan(n)
        ops = n["body"].nodes.map(&:op_type)
        return estdif_scan(n) if n["body"].initializers.key?("#{n["body"].name}_params")
        return float_recursion(n) if ops == %w[Mul Add Identity]
        return rows_recursion(n) if ops == %w[Mul Mul Add Concat Gather Mul Gather Scan Identity]

        start = list(n.inputs[0])
        v = value(n.inputs[1])
        body = n["body"]
        axis = n["scan_input_axes"]&.first
        ok = [2, 3].include?(axis) && n["scan_output_axes"] == [axis] && n["num_scan_inputs"] == 1 && n.inputs.size == 2 &&
             body.nodes.map(&:op_type) == %w[Less Sub Add Div Gather Add Where Identity] && recurrence?(body) &&
             start.all?(-1) && v.shape.size == 4 && plane?(v.shape) && !v.long && image(v) && !v.flat &&
             !HostImage.float?(v.expr)
        raise Error, "Scan of another kind" unless ok

        table = body.initializers.values.find { |t| t.dims == [8192] }.data.unpack("l<*")
        lo, hi = v.expr.lo + table.min, v.expr.hi + table.max
        lo, hi = [lo, 0].max, [hi, 65_535].min
        raise Error, "a recursion outside of 0 to 65535" unless v.expr.lo >= 0 && v.expr.hi <= 65_535

        h, w = v.shape[2, 2]
        l = v.expr.op == :load && v.expr.arg
        s = l && [l.stage.h, l.stage.w] == [h, w] && l.rows == (0...h).to_a && l.cols == (0...w).to_a ? l.stage : rows_of(v.expr, h, w)
        s.full = true
        made = add(axis == 3 ? :recur_along : :recur_down, h, w, src: s, lo: lo, hi: hi)
        made.table = table
        [nil, Value.new(v.shape, whole(made))]
      end

      # A plane of whole numbers as a whole stage
      def int_plane(v, h, w)
        l = v.expr.op == :load && v.expr.arg
        s = l && [l.stage.h, l.stage.w] == [h, w] && l.rows == (0...h).to_a && l.cols == (0...w).to_a ? l.stage : rows_of(v.expr, h, w)
        s.full = true
        s
      end

      # Ints.reach: an ONNX Loop that grows a mask within another until it stays (targets/loop_kernels.rb), which is a flood fill
      def on_Loop(n)
        body = n["body"]
        ok = n.inputs.size == 3 && n.inputs[0] == "" && body && body.nodes.size >= 7
        cand = ok && body.nodes[0].inputs[1]
        go = ok && value(n.inputs[1]).expr
        init = ok && value(n.inputs[2])
        ok &&= go&.op == :const && go.arg != 0 && init.shape.size == 4 && plane?(init.shape)
        h, w = ok ? init.shape[2, 2] : nil
        eight = ok && body.nodes.count { |x| x.op_type == "MaxPool" } == 1
        ok &&= LoopKernels.said(body) == LoopKernels.said(LoopKernels.reach(body.name, cand, eight, h, w))
        c = ok && value(cand)
        ok &&= c.shape == init.shape && c.expr && init.expr && [c.expr, init.expr].all? { |e| !HostImage.float?(e) && e.lo >= 0 && e.hi <= 1 }
        raise Error, "Loop of another kind" unless ok

        s, m = int_plane(init, h, w), int_plane(c, h, w)
        made = add(:reach, h, w, src: s, lo: 0, hi: 1)
        made.also = [m]
        made.at = eight
        Value.new(init.shape, whole(made))
      end

      # Ints.estdif: a Scan over the columns whose state is each line's edge slope
      def estdif_scan(n)
        body = n["body"]
        params = body.initializers["#{body.name}_params"].data
        params = params.unpack("l<*") if params.is_a?(String)
        # prev, next, prev2, next2, prev3 and next3 as the body first reads them
        lines = body.nodes.select { |x| x.op_type == "GatherElements" }.map { |x| x.inputs[0] }
                    .reject { |x| x.start_with?("#{body.name}_") }.values_at(0, 1, 2, 5, 14, 15)
        start = list(n.inputs[0])
        xs = list(n.inputs[1])
        w = xs.size
        h = start.size
        ok = n.inputs.size == 2 && params.size == LoopKernels::ESTDIF.size && lines.size == 6 && start.all?(0) && xs == (0...w).to_a &&
             n["num_scan_inputs"] == 1 && n["scan_input_axes"] == [3] && n["scan_output_axes"] == [3] &&
             !n["scan_input_directions"] && !n["scan_output_directions"] &&
             LoopKernels.said(body) == LoopKernels.said(LoopKernels.estdif(body.name, lines, h, w, params))
        rslope, redge, *, interp = params
        ok &&= rslope.between?(1, 15) && redge.between?(0, 15) && interp.between?(0, 2) && params[2, 3].all? { |v| v.between?(0, 50) }
        vals = ok && lines.map { |x| value(x) }
        ok &&= vals.all? { |v| v.shape == [1, 1, h, w] && v.expr && !HostImage.float?(v.expr) && v.expr.lo >= 0 && v.expr.hi <= 255 }
        raise Error, "Scan of another kind" unless ok

        src = vals.map { |v| int_plane(v, h, w) }
        made = add(:estdif, h, w, src: src[0], lo: 0, hi: 255)
        made.also = src.drop(1)
        made.table = params
        [nil, Value.new([1, 1, h, w], whole(made))]
      end

      # A float32 plane as a whole stage
      def float_plane(v, h, w)
        raise Error, "Scan of another kind" unless image(v) && HostImage.float?(v.expr) && !v.expr.wide

        l = v.expr.op == :load && v.expr.arg
        s = l && [l.stage.h, l.stage.w] == [h, w] && l.rows == (0...h).to_a && l.cols == (0...w).to_a ? l.stage : rows_of(v.expr, h, w)
        s.full = true
        s
      end

      # Ints.lrec: from a state of 0, r = u + a * r along the rows (axis 3) or down the columns (2), either way
      def float_recursion(n)
        body = n["body"]
        axis = n["scan_input_axes"]&.first
        way = n["scan_input_directions"]&.first || 0
        r, u, a = body.inputs.map(&:name)
        mul, add_, same = body.nodes
        ok = [2, 3].include?(axis) && n["scan_input_axes"] == [axis] * 2 && n["scan_output_axes"] == [axis] && n["num_scan_inputs"] == 2 &&
             n["scan_input_directions"] == [way] * 2 && n["scan_output_directions"] == [way] && n.inputs.size == 3 &&
             mul.inputs == [a, r] && add_.inputs == [u, mul.outputs[0]] && same.inputs == add_.outputs &&
             body.outputs.map(&:name) == [add_.outputs[0], same.outputs[0]] && list(n.inputs[0]).all?(&:zero?)
        x, k = n.inputs[1, 2].map { |i| value(i) }
        ok &&= x.shape.size == 4 && plane?(x.shape) && k.shape == x.shape
        raise Error, "Scan of another kind" unless ok

        h, w = x.shape[2, 2]
        x, k = float_plane(x, h, w), float_plane(k, h, w)
        # u + a * r with a from 0 to below 1: no less than the least u if that is not negative, no more than the greatest / (1 - a)
        lo = x.lo >= 0 ? x.lo : -1e30
        hi = k.lo >= 0 && k.hi < 1 ? [x.hi, 0].max / (1 - k.hi) * 1.01 : 1e30
        made = add(axis == 3 ? :lrec_along : :lrec_down, h, w, src: x, lo: lo.to_f, hi: hi.to_f)
        made.also = [k]
        made.before = way == 1
        [nil, Value.new([1, 1, h, w], whole(made))]
      end

      # Ints.dblur_rows: a Scan over the rows whose state is the row before, with a Scan along each row
      def rows_recursion(n)
        body = n["body"]
        p, s = body.inputs.map(&:name)
        m0, m1, sum, both, left, mul_c, start, inner, same = body.nodes
        g = inner["body"]
        f_, ax, bx = g.inputs.map(&:name)
        h_, gg, f, fo = g.nodes
        scalar = ->(name) { (t = body.initializers[name]) && t.data }
        yback = n["scan_input_directions"]&.first || 0
        xback = inner["scan_input_directions"]&.first || 0
        ok = n["scan_input_axes"] == [2] && n["scan_output_axes"] == [2] && n["num_scan_inputs"] == 1 && n.inputs.size == 2 &&
             n["scan_output_directions"] == [yback] && inner["scan_input_axes"] == [2, 2] && inner["scan_output_axes"] == [2] &&
             inner["num_scan_inputs"] == 2 && inner["scan_input_directions"] == [xback] * 2 && inner["scan_output_directions"] == [xback] &&
             g.nodes.map(&:op_type) == %w[Mul Add Add Identity] && m0.inputs[1] == s && m1.inputs[1] == p && sum.inputs == [m0.outputs[0], m1.outputs[0]] &&
             both.inputs == [p, s] && both["axis"] == 2 && left.inputs[0] == both.outputs[0] && mul_c.inputs[1] == left.outputs[0] && start.inputs[0] == s && inner.inputs == [start.outputs[0], sum.outputs[0], mul_c.outputs[0]] &&
             same.inputs == [inner.outputs[1]] && body.outputs.map(&:name) == [inner.outputs[1], same.outputs[0]] &&
             h_.inputs[1] == f_ && gg.inputs == [h_.outputs[0], bx] && f.inputs == [ax, gg.outputs[0]] && fo.inputs == f.outputs &&
             g.outputs.map(&:name) == [f.outputs[0], fo.outputs[0]]
        raise Error, "Scan of another kind" unless ok

        rows = value(n.inputs[1])
        h, w = rows.shape[2, 2]
        first = value(n.inputs[0])
        k = [m0.inputs[0], m1.inputs[0], h_.inputs[0], mul_c.inputs[0]].map { |name| scalar.(name)&.unpack1("e") }
        ok = k.all? && rows.shape.size == 4 && plane?(rows.shape) && first.shape == [1, 1, w] &&
             body.initializers[start.inputs[1]]&.data&.unpack1("q<") == (xback == 1 ? w - 1 : 0) &&
             body.initializers[left.inputs[1]]&.data&.unpack("q<*") == Array.new(w) { |x| x == (xback == 1 ? w - 1 : 0) ? w + x : x + (xback == 1 ? 1 : -1) }
        raise Error, "Scan of another kind" unless ok

        src = float_plane(rows, h, w)
        made = add(:recur_rows, h, w, src: src, lo: -1e30, hi: 1e30)
        made.also = [float_plane(Value.new([1, 1, 1, w], first.expr), 1, w)]
        made.table = k
        made.at = [xback == 1, yback == 1]
        [nil, Value.new([1, 1, h, w], whole(made))]
      end

      # the names of the body's nodes: state, x -> the new state, twice
      def recurrence?(body)
        state, x = body.inputs.map(&:name)
        less, sub, add, div, gather, sum, where, same = body.nodes
        of = ->(name) { (t = body.initializers[name]) && t.dtype == OM::INT32 && t.data.unpack("l<*") }
        state && x && less.inputs[0] == state && of.(less.inputs[1]) == [0] && sub.inputs == [state, x] &&
          add.inputs[0] == sub.outputs[0] && of.(add.inputs[1]) == [65_536] && div.inputs[0] == add.outputs[0] && of.(div.inputs[1]) == [16] &&
          gather.inputs[1] == div.outputs[0] && of.(gather.inputs[0])&.size == 8192 && sum.inputs == [x, gather.outputs[0]] &&
          where.inputs == [less.outputs[0], x, sum.outputs[0]] && same.inputs == where.outputs &&
          body.outputs.map(&:name) == [where.outputs[0], same.outputs[0]]
      end

      # the type of the result must hold it, or the operator wraps
      def int32(v)
        n = v.long ? 63 : 31
        raise Error, "a sum outside of int#{n + 1}" unless HostImage.float?(v.expr) || v.expr.lo >= -2**n && v.expr.hi < 2**n

        v
      end

      def two(n, op) = join(op, n.inputs.map { |i| value(i) })
      # ONNX's ScatterElements that counts: ones are added to a row of zeros at computed places. A stage of its own, over the
      # whole plane of the places
      def on_ScatterElements(n)
        data, at, ones = n.inputs.map { |i| value(i) }
        ok = n["axis"] == 3 && n["reduction"].to_s == "add" && data.expr&.op == :const && data.expr.arg.zero? && ones.expr&.op == :const &&
             ones.expr.arg == 1 && data.shape.size == 4 && at.shape.size == 4 && at.expr && ones.shape == at.shape
        raise Error, "ScatterElements of another kind" unless ok

        bins = data.shape[3]
        h, w = at.flat || at.shape[2, 2]
        raise Error, "a count's place is outside of it" unless at.expr.lo >= 0 && at.expr.hi < bins

        s = rows_of(at.expr, h, w)
        s.full = true
        sums = add(:counts, 1, bins, src: s, lo: 0, hi: h * w)
        sums.full = sums.flat = true
        Value.new(data.shape, whole(sums))
      end

      def on_Identity(n) = value(n.inputs[0])
      def on_Max(n) = n.inputs.map { |i| value(i) }.reduce { |a, b| join(:max, [a, b]) }
      def on_Min(n) = n.inputs.map { |i| value(i) }.reduce { |a, b| join(:min, [a, b]) }
      def on_BitwiseAnd(n) = two(n, :and)
      def on_BitwiseOr(n) = two(n, :or)
      def on_BitwiseXor(n) = two(n, :xor)
      def on_Greater(n) = two(n, :gt)
      def on_Equal(n) = two(n, :eq)
      def on_Where(n) = two(n, :sel)

      # On int32, as scripts/uopgen/vision/cv.rb writes them: the values' types are not kept here, only their ranges
      def on_Add(n) = int32(two(n, :add))
      def on_Sub(n) = int32(two(n, :sub))
      def on_Mul(n) = int32(two(n, :mul))

      def on_Div(n)
        x, y = n.inputs.map { |i| value(i) }
        return join(:div, [x, y]) if HostImage.float?(image(x))

        ok = y.expr&.op == :const && y.expr.arg.positive? && image(x).lo >= 0
        raise Error, "Div of what may be negative, or not by a number" unless ok

        k = y.expr.arg
        s = k.bit_length - 1
        k == 1 << s ? join(:shr, [x, Value.new([], HostImage.const(s))]) : join(:div, [x, y])
      end

      def on_BitwiseNot(n)
        v = value(n.inputs[0])
        raise Error, "BitwiseNot of what may be no uint8" unless image(v).lo >= 0 && v.expr.hi <= 255 && (v.expr.op != :const || v.shape.size == 4)

        join(:sub, [Value.new([], HostImage.const(255)), v])
      end

      def on_Clip(n)
        v = value(n.inputs[0])
        v = join(:max, [v, value(n.inputs[1])]) unless n.inputs[1].to_s.empty?
        n.inputs[2].to_s.empty? ? v : join(:min, [v, value(n.inputs[2])])
      end

      def on_Cast(n)
        v = value(n.inputs[0])
        if !v.float && [OM::FLOAT, OM::DOUBLE].include?(n["to"])
          wide = n["to"] == OM::DOUBLE
          return HostImage.float?(image(v)) && v.expr.wide == wide ? v : Value.new(v.shape, HostImage.float(wide ? :double : :float, v.expr))
        end
        # towards 0, as C does
        v = Value.new(v.shape, HostImage.float(:trunc, v.expr)) if !v.float && HostImage.float?(image(v))
        range = { OM::UINT8 => [0, 255], OM::INT32 => [-2**31, 2**31 - 1], OM::INT64 => [-2**63, 2**63 - 1] }[n["to"]]
        raise Error, "Cast to the type #{n["to"]}" unless range && !v.float && v.expr.lo >= range[0] && v.expr.hi <= range[1]

        Value.new(v.shape, v.expr, long: n["to"] == OM::INT64)
      end

      def f32(x) = HostImage.f32(x)

      { Sqrt: :fsqrt, Floor: :ffloor, Round: :fround }.each do |name, op|
        define_method(:"on_#{name}") do |n|
          v = value(n.inputs[0])
          raise Error, "#{name} of integers" unless !v.float && HostImage.float?(image(v))

          Value.new(v.shape, HostImage.float(op, v.expr))
        end
      end

      def on_DequantizeLinear(n)
        v = value(n.inputs[0])
        q = @constants.quant(n.inputs[1], n.inputs[2])
        ok = q.scales.size == 1 && !v.float && v.expr.lo >= 0 && v.expr.hi <= 255
        raise Error, "DequantizeLinear of another kind" unless ok

        Value.new(v.shape, v.expr, ->(x) { f32((x - q.zeros[0]) * q.scales[0]) })
      end

      # with the DequantizeLinear before it, a table
      def on_QuantizeLinear(n)
        v = value(n.inputs[0])
        q = @constants.quant(n.inputs[1], n.inputs[2])
        raise Error, "QuantizeLinear of another kind" unless v.float && q.scales.size == 1 && q.dtype == OM::UINT8

        t = (0..255).map { |x| ((f32(v.float.(x) / q.scales[0])).round(half: :even) + q.zeros[0]).clamp(0, 255) }
        Value.new(v.shape, HostImage.table(t, v.expr))
      end

      # The same kernel on each channel
      def on_QLinearConv(n)
        v = staged(value(n.inputs[0]))
        x, w, y = [1, 4, 6].map { |i| @constants.quant(n.inputs[i], n.inputs[i + 1]) }
        k = @constants[n.inputs[3]] or raise Error, "QLinearConv with computed weights"
        c = v.shape[1]
        win = OnnxGraph.window(n, v.shape[2..], k.dims[2..])
        ok = (n["group"] || 1) == c && k.dims[0] == c && k.dims[1] == 1 && win.strides == [1, 1] && win.dilations == [1, 1] &&
             win.pads.all?(&:zero?) && [x, w, y].all? { |q| q.scales.size == 1 && q.zeros.size == 1 } && y.dtype == OM::UINT8 &&
             w.zeros == [0] && v.expr.lo >= 0 && v.expr.hi <= 255
        raise Error, "QLinearConv of another kind" unless ok

        kh, kw = win.kernel
        each = k.data.each_slice(kh * kw).to_a
        bias = n.inputs[8].to_s.empty? ? [0] * c : list(n.inputs[8])
        raise Error, "channels with different kernels" unless each.uniq.size == 1 && bias.uniq.size == 1

        weights = each[0].each_slice(kw).to_a
        bias = bias[0] - x.zeros[0] * each[0].sum
        rows, cols = v.shape[2] - kh + 1, v.shape[3] - kw + 1
        raise Error, "an image smaller than the kernel" unless rows.positive? && cols.positive?

        l = v.expr.arg
        at = (0...c).flat_map { |i| (0...rows).map { |r| i * v.shape[2] + r } }
        read = ->(a, b) { HostImage.load(l.stage, at.map { |r| l.rows[r + a] }, l.cols[b, cols]) }
        g = each[0].reduce(0) { |a, b| a.gcd(b) }
        sum = if g.zero? then HostImage.const(0)
              elsif (u, h = product(weights)) && u.count { |a| a != 0 } > 1 && h.count { |a| a != 0 } > 1
                g = u.reduce(0) { |a, b| a.gcd(b) }
                all = (0...l.stage.w).to_a
                down = weighted(u.each_with_index.map { |a, i| [a / g, i] }) { |i| HostImage.load(l.stage, at.map { |r| l.rows[r + i] }, all) }
                pass = add(:rows, at.size, l.stage.w, expr: down)
                weighted(h.each_with_index.to_a) { |i| HostImage.load(pass, (0...at.size).to_a, l.cols[i, cols]) }
              else
                weighted((0...kh).flat_map { |a| (0...kw).map { |b| [weights[a][b] / g, [a, b]] } }) { |a, b| read.(a, b) }
              end
        scale = x.scales[0].to_r * w.scales[0].to_r / y.scales[0].to_r
        requant = ->(t) { (((t * g + bias) * scale).round(half: :even) + y.zeros[0]).clamp(0, 255) }
        e = if sum.op == :const then HostImage.const(requant.(0))
            else HostImage.rescale(sum, scale * g, requant) || HostImage.ties_to_even(sum, g, bias, scale, y.zeros[0], requant)
            end
        Value.new([1, c, rows, cols], e)
      end

      # The sum of weight * load, with the equal weights together
      def weighted(terms)
        terms.reject { |w, _| w.zero? }.group_by { |w, _| w.abs }.sort_by { |w, _| -w }.map do |w, same|
          plus, minus = same.partition { |a, _| a.positive? }.map do |t|
            t.map { |_, i| yield(*i) }.reduce { |a, b| HostImage.alu(:add, a, b) }
          end
          s = minus.nil? ? plus : (plus ? HostImage.alu(:sub, plus, minus) : HostImage.alu(:sub, HostImage.const(0), minus))
          w == 1 ? s : HostImage.alu(:mul, s, HostImage.const(w))
        end.reduce { |a, b| HostImage.alu(:add, a, b) }
      end

      # weights = column * row, as [column, row], or nil
      def product(weights)
        row = weights.find { |r| r.any? { |a| a != 0 } } or return nil
        d = row.reduce(0) { |a, b| a.gcd(b) }
        row = row.map { |a| a / d }
        at = row.index { |a| a != 0 }
        col = weights.map { |r| r[at] / row[at] }
        weights.each_with_index.all? { |r, i| r == row.map { |a| a * col[i] } } ? [col, row] : nil
      end
    end

    # --- the plan: which stages are kept whole, how many rows of the others

    class Plan
      attr_reader :levels, :stages

      def initialize(reader)
        @stages = reader.stages
        prune(reader.outputs)
        in_order
        prune(reader.outputs)
        together
        prune(reader.outputs)
        far
        loop { break if rings }
      end

      # the rows of a stage that a row of s reads: [stage, least of each row, greatest of each row]
      def self.needs(s)
        @needs ||= {}.compare_by_identity
        return @needs[s] ||= stacked(s) if s.stack

        @needs[s] ||= begin
          rows = s.exprs.flat_map(&:loads).group_by { |l| l.arg.stage }.map do |p, ls|
            lists = ls.map { |l| l.arg.rows }.uniq
            [p, lists.size == 1 ? lists[0] : lists.transpose.map(&:min), lists.size == 1 ? lists[0] : lists.transpose.map(&:max)]
          end
          others = s.exprs.flat_map(&:ats).map(&:arg).uniq - rows.map(&:first) # these are whole: any row will do
          rows + others.map { |p| [p, [0] * s.h, [0] * s.h] }
        end
      end

      # The rows of h at which a thread may start are the multiples of this
      def self.starts(h) = h < 256 ? 1 : 8

      # nil for the rows that do not read it
      def self.stacked(s)
        each = s.stack.map { |x| needs(x) }
        each.flat_map { |n| n.map(&:first) }.uniq.map do |p|
          of = each.map { |n| n.find { |q, *| q.equal?(p) } }
          [p, *[1, 2].map { |k| s.at.map { |i, y| of[i] && of[i][k][y] } }]
        end
      end

      def self.forget = @needs = nil

      def sources(s) = s.kind == :rows ? Plan.needs(s).map(&:first) : s.src.is_a?(Stage) ? [s.src, *s.also] : []

      private

      def prune(outputs)
        live = {}.compare_by_identity
        todo = outputs.dup
        while (s = todo.pop)
          todo.concat(sources(s)) unless live[s]
          live[s] = true
        end
        @stages = @stages.select { |s| live[s] || s.kind == :input }
        @stages.each_with_index { |s, i| s.id = i }
      end

      # Two fields that become one image are made one above the other and read in turns. Their rows are made in the order in which
      # they are read, so that few have to be kept, and each thread has as much to do. Readers come before what they read
      def in_order
        @stages.reverse_each do |s|
          next if s.kind != :rows || s.full

          readers = @stages.select { |x| Plan.needs(x).any? { |p, *| p.equal?(s) } }
          sort(s, readers) if s.stack
          Plan.forget if (readers.size == 1 && copied(s, readers[0])) || s.stack
        end
      end

      def sort(s, readers)
        when_read = Hash.new { |h, k| h[k] = [] }
        all = readers.flat_map(&:exprs).flat_map(&:loads).select { |l| l.arg.stage.equal?(s) }.map(&:arg).uniq(&:object_id)
        readers.each do |r|
          own = (r.stack || [r]).map { |x| x.exprs.flat_map(&:loads).select { |l| l.arg.stage.equal?(s) }.map { |l| l.arg.rows }.uniq }
          r.h.times do |y|
            i, row = r.stack ? r.at[y] : [0, y]
            own[i].map { |rows| rows[row] }.uniq.each { |k| when_read[k] << y }
          end
        end
        order = when_read.keys.sort_by { |k| [when_read[k].sum.to_r / when_read[k].size, when_read[k][0], k] }
        return if order == (0...s.h).to_a

        place = order.each_with_index.to_h
        last = 0 # a part may have rows that its reader does not read
        new = all.map { |l| l.rows.map { |k| last = place[k] || last } }
        return unless new.all? { |rows| rows.each_cons(2).all? { |a, b| a <= b } }

        all.zip(new) { |l, rows| l.rows = rows }
        s.at, s.h = s.at.values_at(*order), order.size
      end

      # A row that one loop reads, and that at one place, becomes a variable of that loop
      def together
        gone = {}.compare_by_identity
        all = Hash.new { |h, k| h[k] = [] }.compare_by_identity # who reads each
        read = ->(x) { x.exprs.flat_map(&:loads).map { |l| l.arg.stage }.uniq(&:object_id) }
        @stages.flat_map { |x| x.stack || x.beside || [x] }.uniq(&:object_id).each { |x| read.(x).each { |p| all[p] << x } }
        @stages.dup.reverse_each do |s|
          next if s.kind != :rows || s.full || s.expr.nil? || s.expr.table? || s.expr.op == :load

          readers = all[s]
          x = readers[0]
          next unless readers.size == 1 && x.expr && x.expr.op != :table

          at = x.expr.loads.select { |l| l.arg.stage.equal?(s) }.map { |l| [l.arg.rows, l.arg.cols] }.uniq
          rows, cols = at[0]
          next unless at.size == 1 && rows.uniq.size == rows.size && (cols.size == 1 || HostImage.stride(cols) == 1)

          moved = HostImage.rebuild(s.expr) do |e|
            if e.op == :load then HostImage.load(e.arg.stage, e.arg.rows.values_at(*rows), e.arg.cols.values_at(*cols))
            else HostImage.coef(e.arg.axis, e.arg.list.values_at(*(e.arg.axis == 2 ? rows : cols)), e.wide)
            end
          end
          kept = Expr.new(:keep, [moved], nil, s.lo, s.hi, wide: s.wide)
          x.expr = HostImage.rebuild(x.expr) { |e| e.op == :load && e.arg.stage.equal?(s) ? kept : e }
          read.(s).each { |p| all[p] = all[p].reject { |y| y.equal?(s) || y.equal?(x) } << x }
          gone[s] = true
        end
        return if gone.empty?

        @stages.reject! { |s| gone[s] }
        Plan.forget
      end

      # A reader that only copies s makes it itself, also as a part of an image. Whether there is one
      def copied(s, reader)
        same = lambda do |x|
          e = x.expr
          e&.op == :load && e.arg.stage.equal?(s) && [x.h, x.w] == [s.h, s.w] && e.arg.rows == (0...s.h).to_a && e.arg.cols == (0...s.w).to_a
        end
        return reader.become(s) || true if same.(reader)

        i = reader.stack&.index(&same) or return
        return if reader.stack.each_with_index.any? { |x, k| k != i && Plan.needs(x).any? { |p, *| p.equal?(s) } } || s.beside
        return reader.stack[i].become(s) || true unless s.stack

        n = reader.stack.size
        reader.at = reader.at.map { |k, y| k == i ? [n + s.at[y][0], s.at[y][1]] : [k, y] }
        reader.stack += s.stack
      end

      # What rings would find one after another, each time from the start: stages of which a reader needs too many rows at once, or goes back
      def far
        @stages.each do |s|
          next unless s.kind == :rows

          Plan.needs(s).each do |p, lo, hi|
            next if p.full

            rows = lo.zip(hi).reject { |a, _| a.nil? }
            p.full = true if rows.any? { |a, b| b - a >= MAX_RING } || rows.each_cons(2).any? { |(a, _), (b, _)| b < a }
          end
        end
      end

      # Runs the rows in their order, without the pixels. false: stages had to be made whole, and all changes
      def rings = catch(:again) { ring_sizes }

      def ring_sizes
        level = {}.compare_by_identity
        deep = lambda do |s| # the whole stages before s
          level[s] ||= sources(s).map { |p| deep.(p) + (p.full && !p.there? ? 1 : 0) }.max || 0
        end
        whole = @stages.select { |s| s.full && !s.there? }
        @levels = whole.group_by { |s| [deep.(s), s.kind, s.h] }.sort_by { |k, _| [k[0], k[1].to_s, k[2]] }.map(&:last)
        # all by the number of the stage: this is run for each row of each stage
        lag = Array.new(@stages.size, 0)
        needs = @stages.map { |s| s.kind == :rows ? Plan.needs(s).reject { |p, *| p.full }.map { |p, lo, hi| [p, p.id, lo, hi] } : [] }
        @levels.each do |group|
          next if group[0].kind != :rows

          at, low = [], []
          now, last = 0, [] # the row that is made, and the last one that needs each stage
          # one run finds all that have to be whole, but for those that were ahead only because another one read them
          found, doubt = false, {}.compare_by_identity
          keep = lambda do |p|
            throw :again, false if doubt[p]

            found = p.full = true
            todo = sources(p)
            while (q = todo.pop)
              todo.concat(sources(q)) unless doubt[q]
              doubt[q] = true
            end
          end
          run = lambda do |s, y|
            own = needs[s.id]
            own.each do |p, i, lo, hi|
              from = lo[y] or next
              next if p.full

              last[i] = now if last[i].nil? || last[i] < now
              next keep.(p) if low[i] && from < low[i]

              low[i] = from
              at[i] = from if at[i].nil? || at[i] < from
              while at[i] <= hi[y]
                run.(p, at[i])
                at[i] += 1
              end
            end
            # now that all is made: the rows of one may have needed more of another, whose first row is still to be read
            own.each do |p, i, lo, _|
              from = lo[y] or next
              next if p.full

              lag[i] = at[i] - from if lag[i] < at[i] - from
              keep.(p) if lag[i] > MAX_RING
            end
          end
          all = lambda do |y|
            now = y
            group.each { |s| run.(s, y) }
          end
          seen = Array.new(group[0].h) { |y| all.(y) && at.dup }
          return false if found

          # A thread may start at any of these rows, and then needs more rows at once than one that comes from above, until it is where that is
          k = Plan.starts(group[0].h)
          (k...group[0].h).step(k) do |start|
            at, low = [], []
            (start...group[0].h).each do |y|
              all.(y)
              was = seen[y]
              break if was == at || was.each_index.all? { |i| at[i] == was[i] || was[i].nil? || last[i] <= y }
            end
            return false if found
          end
        end
        @stages.each { |s| s.ring = 1 << (lag[s.id] - 1).bit_length if lag[s.id].positive? }
        true
      end
    end

    # --- C

    class Emitter
      def initialize(reader, plan)
        @r, @plan = reader, plan
        @c = []
      end

      def run
        rows = @plan.stages.select { |s| s.kind == :rows }
        temps = @plan.stages.select { |s| s.full && !s.there? && s.out.nil? }
        rings = rows.reject(&:full)
        @c << PRELUDE
        @plan.stages.each { |s| given(s) if s.kind == :given }
        @c << FIR if rows.any? { |s| s.fir || (s.stack || s.beside)&.any?(&:fir) }
        @c << "typedef struct {\n  const uint8_t *const *in; uint8_t *const *out;"
        temps.each { |s| @c << "  #{s.type} *t#{s.id};" }
        @firs = rows.flat_map { |s| (p = s.stack || s.beside) ? p.each_with_index.filter_map { |x, i| "fir#{s.id}_#{i}" if x.fir } : s.fir ? ["fir#{s.id}"] : [] }
        @firs.each { |f| @c << "  const image_fir *#{f};" }
        rings.each { |s| @c << "  int n#{s.id}; #{s.type} r#{s.id}[#{s.ring}][#{pitch(s)}] __attribute__((aligned(64)));" }
        @c << "} C;\n"
        rows.each do |s|
          (s.stack || s.beside)&.each_with_index { |x, i| stage(x, "#{s.id}_#{i}") }
          s.stack || s.beside ? joined(s) : stage(s)
        end
        levels
        size = temps.map { |s| "  if (!(p->temp[#{temps.index(s)}] = aligned_alloc(64, #{(s.h * pitch(s) * BYTES[s.type] + 63) / 64 * 64}))) return 0;" }
        set = temps.map { |s| "    c->t#{s.id} = p->temp[#{temps.index(s)}];" } + @firs.each_with_index.map { |f, i| "    c->#{f} = p->temp[#{temps.size + i}];" }
        @c << format(API, temps: temps.size + @firs.size, allocate: (size + @firs.each_with_index.map { |f, i| "  if (!(p->temp[#{temps.size + i}] = #{f}_new())) return 0;" }).join("\n"), set: set.join("\n"),
                          calls: @plan.levels.each_index.map { |i| "    level#{i}(c, t, n);\n    #pragma omp barrier" }.join("\n"),
                          inputs: @r.inputs.size, outputs: @r.outputs.size)
        @c.join("\n") + "\n"
      end

      private

      # the elements of a row in memory: images are as they come, what is ours is aligned
      def pitch(s) = s.there? || s.out || s.flat ? s.w : (s.w * BYTES[s.type] + 63) / 64 * 64 / BYTES[s.type]

      def row(s, y)
        case
        when s.kind == :input then "(c->in[#{@r.inputs.index(s)}] + (int64_t)(#{y}) * #{s.w})"
        when s.kind == :given then "(g#{s.id}.v + (int64_t)(#{y}) * #{s.w})"
        when s.out then "(c->out[#{s.out}] + (int64_t)(#{y}) * #{s.w})"
        when s.full then "(c->t#{s.id} + (int64_t)(#{y}) * #{pitch(s)})"
        else "c->r#{s.id}[#{s.ring == 1 ? 0 : "(#{y}) & #{s.ring - 1}"}]"
        end
      end

      # The numbers of a plane that the model has. gcc reads a string much faster than a list
      def given(s)
        bytes, text = s.src.pack(PACK[s.type]), (0..255).map { |b| (32..126).cover?(b) && !"\"?\\".include?(b.chr) ? b.chr : format("\\%03o", b) }
        @c << "static const union { char b[#{bytes.size + 1}]; #{s.type} v[#{s.src.size}]; } g#{s.id} __attribute__((aligned(64))) = {"
        @c << (0...bytes.size).step(64).map { |i| "  \"#{text.values_at(*bytes.byteslice(i, 64).bytes).join}\"" }.join("\n") << "};\n"
      end

      # [from, to, slopes]: the longest part in which every list goes up or down by a step of its own
      def straight(lists, n)
        a, b, slopes = 0, 1, [1] * lists.size
        from, now = 0, nil
        (1...n).each do |i|
          step = lists.map { |l| l[i] - l[i - 1] }
          if step.any? { |d| d.zero? || d.abs > 4 } then from, now = i, nil
          elsif step != now then from, now = i - 1, step
          end
          a, b, slopes = from, i + 1, now if now && i + 1 - from > b - a
        end
        [a, b, slopes]
      end

      def at(l, a, slope, v)
        case slope
        when 1 then offset(v, l[a] - a)
        when -1 then "#{l[a] + a} - #{v}"
        else offset("#{slope} * #{v}", l[a] - slope * a)
        end
      end

      def offset(v, o) = o.zero? ? v : "#{v} #{o.negative? ? "-" : "+"} #{o.abs}"

      def ints(name, l, type = "int")
        "  static const #{type} #{name}[] = {#{l.join(",").gsub(/(.{100,}?),/, "\\1,\n    ")}};"
      end

      # y's row in each list: a formula, or a table before and after the part where there is one
      def rows(s, lists, names)
        a, b, slope = straight(lists, s.h)
        @c << "  int #{names.join(", ")};"
        if (b - a) * 4 < s.h # few of them: a table for all
          names.each_with_index { |v, i| @c << ints("#{v}t", lists[i]) }
          return @c << "  #{names.map { |v| "#{v} = #{v}t[y];" }.join(" ")}"
        end
        fast = names.each_with_index.map { |v, i| "#{v} = #{at(lists[i], a, slope[i], "y")};" }.join(" ")
        return @c << "  #{fast}" if a.zero? && b == s.h

        rest = [*0...a, *b...s.h]
        names.each_with_index { |v, i| @c << ints("#{v}t", rest.map { |y| lists[i][y] }) }
        @c << "  if (y >= #{a} && y < #{b}) { #{fast} }"
        @c << "  else { const int e = y < #{a} ? y : y - #{b - a}; #{names.map { |v| "#{v} = #{v}t[e];" }.join(" ")} }"
      end

      # The rows ys of p, and those between them, in their order
      def make(p, ys)
        @c << "  { int lo = #{ys[0]}, hi = #{ys[0]};#{ys[1..].map { |v| " if (#{v} < lo) lo = #{v}; if (#{v} > hi) hi = #{v};" }.join}"
        @c << "    if (c->n#{p.id} < lo) c->n#{p.id} = lo;"
        @c << "    for (; c->n#{p.id} <= hi; c->n#{p.id}++) row#{p.id}(c, c->n#{p.id}, #{row(p, "c->n#{p.id}")}); }"
      end

      # The rows of the images one above the other, or next to each other
      def joined(s)
        @c << "// #{s.h} x #{s.w} #{s.type}#{s.full ? "" : ", #{s.ring} rows kept"}"
        @c << "static void row#{s.id}(C *c, int y, #{s.type} *restrict d) {"
        raise Error, "images of different types in one" unless (s.stack || s.beside).map(&:type).uniq == [s.type]

        # what several of them read, from the first row that any of them needs: where a thread starts, the others are not there yet
        both = s.beside ? Plan.needs(s).select { |p, *| !p.full && s.beside.count { |x| Plan.needs(x).any? { |q, *| q.equal?(p) } } > 1 } : []
        unless both.empty?
          lists = both.flat_map { |_, lo, hi| [lo, hi] }.uniq
          rows(s, lists, lists.each_index.map { |i| "y#{i}" })
          both.each { |p, lo, hi| make(p, [lo, hi].map { |l| "y#{lists.index(l)}" }.uniq) }
        end
        left = 0
        s.beside&.each_with_index do |x, i|
          @c << "  row#{s.id}_#{i}(c, y, d#{" + #{left}" if left.positive?});"
          left += x.w
        end
        return @c << "}\n" if s.beside

        @c << ints("part", s.at.map(&:first)).sub("int", "uint8_t") << ints("at", s.at.map(&:last))
        raise Error, "an image of #{s.stack.size} parts" if s.stack.size > 256

        @c << "  switch (part[y]) {"
        s.stack.each_index { |i| @c << "    case #{i}: row#{s.id}_#{i}(c, at[y], d); break;" if s.at.any? { |k, _| k == i } }
        @c << "  }\n}\n"
      end

      def key(l) = [l.arg.stage.id, l.arg.rows, l.arg.cols]

      def stage(s, id = s.id)
        exprs = s.exprs
        w = s.pack ? s.w / s.pack.size : s.w
        loads = exprs.flat_map(&:loads).uniq { |l| key(l) }
        coefs = exprs.flat_map(&:coefs).map(&:arg).uniq
        lists = loads.map { |l| l.arg.rows }.uniq
        ats = exprs.flat_map(&:ats).map(&:arg).uniq
        body = []
        @c << "// #{s.h} x #{s.w} #{s.type}#{s.full ? "" : ", #{s.ring} rows kept"}"
        fir(s, id) if s.fir
        table = s.expr&.op == :table && s.expr.arg.size <= 256 && %w[uint8_t int8_t].include?(s.type) && s.expr.args[0].op == :load && loads[0].arg.stage.type == "uint8_t"
        plain = ->(e) { e.op == :load || (e.op == :const && !s.pack) }
        params = loads.each_with_index.map { |l, i| "#{l.arg.stage.type} v#{i}" } + coefs.each_with_index.map { |k, i| "#{number(k)} k#{i}" } + ats.map { |p| "const #{p.type} *restrict a#{p.id}" }
        exprs.each_with_index do |e, i|
          next if table || plain.(e)

          e.leaves(:table).each { |t| lut(t) }
          @kept, lines = {}.compare_by_identity, []
          e.leaves(:keep).each do |k| # those inside of others come first
            t = HostImage.type(k.lo, k.hi, k.wide)
            lines << "  const #{t} t#{@kept.size} = (#{t})#{code(k.args[0], loads, coefs)};\n"
            @kept[k] = "t#{@kept.size}"
          end
          # always: gcc leaves large ones out of the loop, which then is no vector loop
          @c << "static inline __attribute__((always_inline)) #{s.type} f#{id}_#{i}(#{params.join(", ")}) {#{"\n" + lines.join + " " unless lines.empty?} return (#{s.type})#{code(e, loads, coefs)}; }"
        end
        top = @c.size # (functions that the row needs and that are made with its body go before it)
        @c << "static void row#{id}(C *c, int y, #{s.type} *restrict d) {"
        rows(s, lists, lists.each_index.map { |i| "y#{i}" }) unless lists.empty?
        coefs.each_with_index do |k, i|
          @c << ints("w#{i}", k.list.map { |v| literal(v, k.wide) }, number(k))
          @c << "  const #{number(k)} k#{i} = w#{i}[y];" if k.axis == 2
        end
        Plan.needs(s).each do |p, *|
          make(p, loads.select { |l| l.arg.stage == p }.map { |l| "y#{lists.index(l.arg.rows)}" }.uniq) unless p.full
        end
        ptr = loads.map { |l| [l.arg.stage, lists.index(l.arg.rows)] }.uniq
        ptr.each_with_index { |(p, y), i| body << "  const #{p.type} *restrict p#{i} = #{row(p, "y#{y}")};" }
        ats.each { |p| body << "  const #{p.type} *restrict a#{p.id} = #{row(p, "0")};" }
        of = loads.map { |l| ptr.index([l.arg.stage, lists.index(l.arg.rows)]) }
        cols = loads.map { |l| l.arg.cols }
        if s.fir
          body << "  fir#{id}_row(c->fir#{id}, d, p0);"
        elsif table
          t = (s.expr.arg + [0] * (256 - s.expr.arg.size)).map { |v| v & 255 } # (the bytes of the result, as they are)
          if (s.expr.args[0].lo..s.expr.args[0].hi).all? { |v| t[v] == v } # (the pixels as they are)
            body << "  memcpy(d, p0 + #{cols[0][0]}, #{s.w});"
          else
            body << "  static const uint8_t t[256] __attribute__((aligned(64))) = {#{t.join(",").gsub(/(.{100,}?),/, "\\1,\n    ")}};"
            body << "  image_table(#{"(uint8_t *)" unless s.type == "uint8_t"}d, p0 + #{cols[0][0]}, t, #{s.w});"
          end
        elsif !s.pack && loads.empty? && ats.empty? && coefs.none? { |k| k.axis == 3 } && s.type == "uint8_t"
          body << "  (void)c; (void)y;"
          body << "  memset(d, #{s.expr.op == :const ? s.expr.arg : "f#{id}_0(#{coefs.each_index.map { |i| "k#{i}" }.join(", ")})"}, #{s.w});"
        else
          # the numbers from which each result is made: v of the loads, x of the column
          each = lambda do |v, x, d|
            at = v + coefs.each_with_index.map { |k, i| k.axis == 2 ? "k#{i}" : "w#{i}[#{x}]" } + ats.map { |p| "a#{p.id}" }
            exprs.each_with_index.map do |e, i|
              r = if e.op == :load then v[loads.index { |l| key(l) == key(e) }]
                  elsif plain.(e) then literal(e.arg, e.wide)
                  else "f#{id}_#{i}(#{at.join(", ")})"
                  end
              "d[#{s.pack ? "#{exprs.size} * (#{d}) + #{i}" : d}] = #{r};"
            end.join(" ")
          end
          a, b, slope = cols.empty? ? [0, w, []] : straight(cols, w)
          rest = [*0...a, *b...w]
          unless rest.empty?
            uniq = cols.uniq
            uniq.each_with_index { |l, i| body << ints("x#{i}", rest.map { |x| l[x] }) }
            v = loads.each_index.map { |i| "p#{of[i]}[x#{uniq.index(cols[i])}[k]]" }
            x = "k < #{a} ? k : k + #{b - a}"
            body << "  for (int k = 0; k < #{rest.size}; k++) { #{each.(v, x, x)} }"
          end
          if s.expr&.op == :load && slope == [1] && BYTES[s.type] == 1 && b > a
            body << "  memcpy(d + #{a}, p0 + #{cols[0][a]}, #{b - a});"
          elsif b > a
            v = loads.each_index.map { |i| "p#{of[i]}[#{at(cols[i], a, slope[i], "x")}]" }
            pairs = slope.all?(1) && HostImage.dot(s)
            if pairs
              body << "  int x = #{a};"
              body << pairs(s, pairs, b) { |l| "p#{of[i = loads.index { |k| key(k) == key(l) }]} + #{at(cols[i], a, 1, "x")}" }
            end
            loop = "  #pragma GCC ivdep\n  for (#{"int x = #{a}" unless pairs}; x < #{b}; x++) { #{each.(v, "x", "x")} }"
            args = lambda do |k, x|
              [loads.each_index.map { |i| "p#{of[i]}[#{at(cols[i], a, slope[i], x)}]" } + coefs.each_with_index.map { |c, i| c.axis == 2 ? "k#{i}" : "x#{i}[#{k}]" } +
                 ats.map { |g| "a#{g.id}" }, s.pack ? "#{exprs.size} * (#{x})" : x]
            end
            apart = !pairs && split(s, id, exprs, loads, coefs, ats, params, a, b, &args)
            tables = !pairs && !apart && looked(s, id, exprs, loads, coefs, ats, params, a, b, &args)
            apart ||= tables || (!pairs && mixed(s, id, exprs, loads, coefs, ats, params, a, b, &args))
            # (with AVX2, nfcc makes gathers of the reads of tables in one loop, as gcc does)
            when_apart = tables ? "#if defined(__EDG__) && !defined(IMAGE_TAKE)" : "#ifdef __EDG__"
            body << (apart ? "#{when_apart}\n#{apart}\n#else\n#{loop}\n#endif" : loop)
          end
        end
        @c.insert(top, *@helpers.shift(@helpers.size)) if @helpers
        @c.concat(body) << "}\n"
      end

      # A row that reads pixels at places that it computes, for a compiler without gathers (nfcc): a part of the row at a time,
      # first the places, then what is there, and the rest of the arithmetic with that, so that the first and the last are
      # vector loops. nil: no such reads, or a place that needs one itself. The block: the arguments for pixel x, k of the part.
      # What a place needs is often most of what the result needs (the weights of a warp come from the place). So what of e is
      # not made of the reads, and is made anyway with the places, is made there and kept for the last loop. [] when keeping
      # it costs about what making it does: fewer than CARRY operations (a division is 10), fewer than 4 for each value, or
      # more than 8 values.
      CARRY = 24
      def carried(e, reads)
        at = reads.to_h { |r| [r.object_id, true] }
        args = lambda do |x|
          w = words(x)
          w || (x.op == :keep ? x.args[0, 1] : x.args)
        end
        dep = {}.compare_by_identity
        of = ->(x) { dep.fetch(x) { dep[x] = at.key?(x.object_id) || args.(x).map { |y| of.(y) }.any? } }
        cuts, seen = {}.compare_by_identity, {}.compare_by_identity
        walk = lambda do |x|
          next if seen[x] || at.key?(x.object_id)

          seen[x] = true
          if of.(x) then args.(x).each { |y| walk.(y) }
          elsif !%i[const coef load].include?(x.op) then cuts[x] = true
          end
        end
        walk.(e)
        work, todo = {}.compare_by_identity, cuts.keys
        while (x = todo.pop)
          next if work[x] || %i[const coef load].include?(x.op)

          work[x] = true
          todo.concat(args.(x))
        end
        cuts.size.between?(1, 8) && work.keys.sum { |x| x.op == :fdiv ? 10 : 1 } >= [CARRY, 4 * cuts.size].max ? cuts.keys : []
      end

      def split(s, id, exprs, loads, coefs, ats, params, a, b)
        gathers = exprs.each_with_index.map do |e, i|
          reads = [e, *e.leaves(:keep)].flat_map { |x| x.leaves(:at) }.uniq(&:object_id)
          return if reads.any? { |r| [r.args[0], *r.args[0].leaves(:keep)].any? { |x| !x.leaves(:at).empty? } }

          [e, i, reads]
        end
        return if gathers.all? { |_, _, reads| reads.empty? }

        places, got, values, names, kept = [], {}, [], [], []
        asks = [] # of each place: the place, and the code that computes it
        @words = true # (the loops made here are to be vector loops)
        gathers.each do |e, i, reads|
          @kept, keeps, mine = {}.compare_by_identity, [], {}.compare_by_identity
          @got = mine
          e.leaves(:keep).each do |k|
            t = HostImage.type(k.lo, k.hi, k.wide)
            late = !k.args[0].leaves(:at).empty? || k.args[0].op == :at
            reads.each { |r| mine[r] ||= "g#{got[[i, r.object_id]]}" if got[[i, r.object_id]] } if late
            keeps << [late, t, "t#{@kept.size}", k]
            @kept[k] = "t#{@kept.size}"
          end
          reads.each do |r|
            n = got[[i, r.object_id]] = names.size
            mine[r] = "g#{n}"
            names << r.arg
            @got = nil
            @wide = true # (the places are of 32 bits)
            early = keeps.reject { |late, *| late }.map { |_, t, name, k| "  const #{lane(t)} #{name} = (#{lane(t)})#{code(k.args[0], loads, coefs)};\n" }.join
            body = "{#{"\n" + early + " " unless early.empty?} return #{code(r.args[0], loads, coefs)}; }"
            (@helpers ||= []) << "static inline __attribute__((always_inline)) int32_t j#{id}_#{n}(#{params.join(", ")}) #{body}"
            asks[n] = [r.args[0], body]
            @wide = false
            places << n
            @got = mine
          end
          carry = e.op == :load ? [] : carried(e, reads)
          unless carry.empty?
            @wide = true
            @got = nil
            early = keeps.reject { |late, *| late }.map { |_, t, name, k| "  const #{lane(t)} #{name} = (#{lane(t)})#{code(k.args[0], loads, coefs)};\n" }.join
            carry = carry.map do |x|
              t = lane(HostImage.type(x.lo, x.hi, x.wide))
              value = [t, "{#{"\n" + early + " " unless early.empty?} return (#{t})#{code(x, loads, coefs)}; }"]
              n = kept.index(value) # (two of the same are kept once)
              unless n
                n = kept.size
                (@helpers ||= []) << "static inline __attribute__((always_inline)) #{t} q#{id}_#{n}(#{params.join(", ")}) #{value[1]}"
                kept << value
              end
              [x, n]
            end
            carry.each { |x, n| mine[x] = "c#{n}" }
            @got = mine
          end
          # a table of 32-bit numbers around the rest (the loop would not be a vector loop with it): the places of the
          # table first, then what it holds there
          table = e.op == :table
          @wide = table || [e, *e.leaves(:keep)].any? { |x| lanes32?(x) }
          all = keeps.filter_map { |_, t, name, k| "  const #{lane(t)} #{name} = (#{lane(t)})#{code(k.args[0], loads, coefs)};\n" unless mine.key?(k) }.join
          own = reads.map { |r| got[[i, r.object_id]] }
          value = own.map { |n| "#{names[n].type} g#{n}" }
          result = if table then code(e.args[0], loads, coefs)
                   else e.op == :load ? "v#{loads.index { |l| key(l) == key(e) }}" : "(#{s.type})#{code(e, loads, coefs)}"
                   end
          used = carry.map(&:last).uniq
          value += used.map { |n| "#{kept[n][0]} c#{n}" }
          own = [own, used]
          (@helpers ||= []) << "static inline __attribute__((always_inline)) #{table ? "int32_t" : s.type} h#{id}_#{i}(#{(params + value).join(", ")}) {#{"\n" + all + " " unless all.empty?} return #{result}; }"
          values << [i, own, table && [@luts[e.arg], HostImage.float?(e) ? "float" : "int32_t"]]
          @got = nil
          @wide = false
        end
        @words = false
        args, place = yield("k", "(at + k)") # in parentheses: an index may be 33 - x, or 2 * x
        out = ["  for (int at = #{a}; at < #{b}; at += 256) {", "    const int n = #{b} - at < 256 ? #{b} - at : 256;"]
        coefs.each_with_index { |c, i| out << "    const #{number(c)} *restrict x#{i} = w#{i} + at;" unless c.axis == 2 }
        # each column's numbers are loaded once an iteration, so that what is made of them is made once
        written = args
        args = args.map { |x| x.sub(/\Ax(\d+)\[k\]\z/, 'y\1') }
        lets = coefs.each_with_index.filter_map { |c, i| "const #{number(c)} y#{i} = x#{i}[k]; " unless c.axis == 2 }.join
        args = args.each_with_index.map do |x, i|
          next x unless i < loads.size && x.match?(/\A\w+\[[^\[\]]*\bk\b[^\[\]]*\]\z/)

          lets += "const #{loads[i].arg.stage.type} z#{i} = #{x}; "
          "z#{i}"
        end
        # places that are a row as it is, or those of another read, are not copied
        ready = asks.map.with_index do |(x, body), n|
          row = passed(x, loads, written)
          next row if row

          m = asks.index { |_, other| other == body }
          "o#{m}" if m < n
        end
        names.each_with_index { |g, n| out << "#{"    int32_t o#{n}[256];\n" unless ready[n]}    #{g.type} u#{n}[256];" }
        kept.each_with_index { |(t, _), n| out << "    #{t} c#{n}[256];" }
        # in one loop, unless it would ask for more tests of overlapping arrays than the vectorizer makes (vec.cpp: 8)
        together = loads.count { |l| l.arg.stage.kind != :given } * places.size <= 8 ? [places] : places.map { |n| [n] }
        together.each_with_index do |some, g|
          sets = some.reject { |n| ready[n] }.map { |n| "o#{n}[k] = j#{id}_#{n}(#{args.join(", ")});" }
          sets += kept.each_index.map { |n| "c#{n}[k] = q#{id}_#{n}(#{args.join(", ")});" } if g == together.size - 1
          out << "    #pragma GCC ivdep\n    for (int k = 0; k < n; k++) { #{lets}#{sets.join(" ")} }" unless sets.empty?
        end
        ready.each_with_index { |from, n| out << "    const int32_t *o#{n} = #{from};" if from }
        reads = "    for (int k = 0; k < n; k++) { #{names.each_with_index.map { |g, n| "u#{n}[k] = a#{g.id}[o#{n}[k]];" }.join(" ")} }"
        # not where the places take a division: the divider is what such a row waits for, and gathers, in a loop of their own, only
        # add to that (perspective, 1080p: 8.7 ms with them, 5.2 with the reads one at a time)
        divided = gathers.any? { |_, _, reads| reads.any? { |r| [r.args[0], *r.args[0].leaves(:keep)].any? { |x| !x.leaves(:fdiv).empty? } } }
        if names.all? { |g| g.type == "uint8_t" }
          takes = names.each_with_index.map { |g, n| "#{divided ? "image_pick" : "IMAGE_BYTES"}(u#{n}, a#{g.id}, o#{n}, n);" }
          reads = "#ifdef IMAGE_TAKE\n    #{takes.join(" ")}\n#else\n#{reads}\n#endif"
        end
        out << reads
        at = ->(i) { "d[#{s.pack ? "#{place} + #{i}" : place}]" }
        call = ->(i, own, carry) { "h#{id}_#{i}(#{(args + own.map { |n| "u#{n}[k]" } + carry.map { |n| "c#{n}[k]" }).join(", ")})" }
        each = values.map { |i, (own, carry), table| "#{table ? "p#{i}_[k]" : at.(i)} = #{call.(i, own, carry)};" }
        values.each { |i, _, table| out << "    int32_t p#{i}_[256];\n    #{table[1]} r#{i}_[256];" if table }
        out << "    #pragma GCC ivdep\n    for (int k = 0; k < n; k++) { #{lets}#{each.join(" ")} }"
        stored = values.filter_map do |i, _, table|
          next unless table

          out << "    image_words(r#{i}_, #{table[0]}, p#{i}_, n);"
          "#{at.(i)} = (#{s.type})r#{i}_[k];"
        end
        out << "    #pragma GCC ivdep\n    for (int k = 0; k < n; k++) { #{stored.join(" ")} }" unless stored.empty?
        out << "  }"
        out.join("\n")
      end

      # Where the places x of a part of a row are those that another row holds as they are: that part of it. args: how the
      # loads of the row are written, at the place k of the part that starts at `at`.
      def passed(x, loads, args)
        return unless x.op == :load

        i = loads.index { |l| key(l) == key(x) }
        return unless i && %w[int32_t uint32_t].include?(loads[i].arg.stage.type)

        m = args[i].match(/\A(\w+)\[\(at \+ k\)( [-+] \d+)?\]\z/)
        m && "(const int32_t *)#{m[1]} + at#{m[2]}"
      end

      # A row that reads tables of 32-bit numbers at places that it computes, for a compiler without gathers (nfcc): a part of
      # the row at a time, the places first, then what the tables hold there, then the rest, so that what is around the reads
      # is in vector loops. A table at a place made from another table's value is read after it. nil: no such read, a table
      # of double, or so little arithmetic around the reads that keeping the parts costs more than it gains.
      def looked(s, id, exprs, loads, coefs, ats, params, a, b)
        return unless ats.empty? && b - a >= 64

        depth, work = {}.compare_by_identity, {}.compare_by_identity
        # [the tables read in x and not inside of another read, the values kept that x uses]
        uses = lambda do |x, tables, keeps|
          if x.op == :table then tables[x] = true
          elsif x.op == :keep
            next if keeps[x]

            uses.(x.args[0], tables, keeps)
            keeps[x] = true # (after those inside of it)
          else
            work[x] = true unless %i[const coef load].include?(x.op)
            x.args.each { |y| uses.(y, tables, keeps) }
          end
        end
        need = lambda do |x|
          uses.(x, t = {}.compare_by_identity, k = {}.compare_by_identity)
          [t.keys, k.keys]
        end
        order = []
        visit = lambda do |x|
          next if depth[x]

          tables, = need.(x.args[0])
          tables.each { |t| visit.(t) }
          depth[x] = 1 + (tables.map { |t| depth[t] }.max || 0)
          order << x
        end
        outer = exprs.map { |e| need.(e) }
        outer.each { |tables, keeps| (tables + keeps.flat_map { |k| need.(k.args[0])[0] }).each { |t| visit.(t) } }
        return if order.empty? || order.size > 16 || order.any? { |t| t.wide && HostImage.float?(t) }
        # (a row that is what a table holds is read straight into the row, with nothing kept on the way: nlmeans, 1080p: 38 ms
        # with its such rows read one at a time, 31 with gathers)
        whole = !s.pack && exprs.size == 1 && exprs[0].op == :table && s.type == (HostImage.float?(exprs[0]) ? "float" : "int32_t")
        return if !whole && work.size < 2 * order.size

        names = {}.compare_by_identity
        order.each_with_index { |t, n| names[t] = "t#{n}" }
        type = order.map { |t| HostImage.float?(t) ? "float" : "int32_t" }
        @words = true
        @wide = true
        # a function of the row's arguments and the values that are read before it
        helper = lambda do |name, result, x|
          got, keeps = need.(x)
          seen = {}.compare_by_identity
          all = []
          add = lambda do |k|
            next if seen[k]

            seen[k] = true
            tables, inner = need.(k.args[0])
            inner.each { |i| add.(i) }
            got |= tables
            all << k
          end
          keeps.each { |k| add.(k) }
          @got = names
          @kept = {}.compare_by_identity
          lines = all.map do |k|
            t = lane(HostImage.type(k.lo, k.hi, k.wide))
            line = "  const #{t} k#{@kept.size}_ = (#{t})#{code(k.args[0], loads, coefs)};\n"
            @kept[k] = "k#{@kept.size}_"
            line
          end
          body = code(x, loads, coefs)
          got = order & got
          value = got.map { |t| "#{type[order.index(t)]} #{names[t]}" }
          (@helpers ||= []) << "static inline __attribute__((always_inline)) #{result} #{name}(#{(params + value).join(", ")}) {#{"\n" + lines.join + " " unless lines.empty?} return (#{result})#{body}; }"
          @got = nil
          got.map { |t| order.index(t) }
        end
        places = order.each_with_index.map { |t, n| helper.("i#{id}_#{n}", "int32_t", t.args[0]) }
        values = exprs.each_with_index.map { |e, i| helper.("h#{id}_#{i}", s.type, e) }
        @wide = false
        @words = false
        args, place = yield("k", "(at + k)")
        args = args.map { |x| x.sub(/\Ax(\d+)\[k\]\z/, 'y\1') }
        lets = coefs.each_with_index.filter_map { |c, i| "const #{number(c)} y#{i} = x#{i}[k]; " unless c.axis == 2 }.join
        call = ->(name, used) { "#{name}(#{(args + used.map { |n| "t#{n}[k]" }).join(", ")})" }
        out = ["  for (int at = #{a}; at < #{b}; at += 256) {", "    const int n = #{b} - at < 256 ? #{b} - at : 256;"]
        coefs.each_with_index { |c, i| out << "    const #{number(c)} *restrict x#{i} = w#{i} + at;" unless c.axis == 2 }
        ready = order.map { |t| passed(t.args[0], loads, args) }
        # a row that is what a table holds at the places is read into it
        direct = !s.pack && exprs.size == 1 && place == "(at + k)" && order.index { |t| t.equal?(exprs[0]) }
        direct = nil unless direct && s.type == type[direct] && places.none? { |used| used.include?(direct) }
        order.each_index { |n| out << "#{"    int32_t o#{n}[256];\n" unless ready[n]}#{"    #{type[n]} t#{n}[256];" unless n == direct}".chomp }
        order.each_index.group_by { |n| depth[order[n]] }.sort.each do |_, level|
          level.reject { |n| ready[n] }.each_slice(4) do |some|
            out << "    #pragma GCC ivdep\n    for (int k = 0; k < n; k++) { #{lets}#{some.map { |n| "o#{n}[k] = #{call.("i#{id}_#{n}", places[n])};" }.join(" ")} }"
          end
          level.each do |n|
            out << "    const int32_t *o#{n} = #{ready[n]};" if ready[n]
            out << "    image_words(#{n == direct ? "d + at" : "t#{n}"}, #{@luts[order[n].arg]}, o#{n}, n);"
          end
        end
        return (out << "  }").join("\n") if direct

        each = values.each_with_index.map { |used, i| "d[#{s.pack ? "#{place} + #{i}" : place}] = #{call.("h#{id}_#{i}", used)};" }
        out << "    #pragma GCC ivdep\n    for (int k = 0; k < n; k++) { #{lets}#{each.join(" ")} }" << "  }"
        out.join("\n")
      end

      # A row whose arithmetic is mostly of 16 bits and ends in one of 32 bits (integers or floats), for a compiler that has one lane width in a loop
      # (nfcc): a part of the row at a time, first the values of 16 bits from which the wide end is made, then that end. So the
      # first loop has twice as many lanes. nil: no such row, too little to gain, or more values between them than CUTS.
      CUTS = 32
      def mixed(s, id, exprs, loads, coefs, ats, params, a, b)
        return unless ats.empty? && exprs.size == 1 && exprs[0].op != :load && b - a >= 64

        e = exprs[0]
        wide = {}.compare_by_identity
        short = ->(x) { x.lo >= -32_768 && x.hi <= 32_767 || x.lo >= 0 && x.hi <= 65_535 }
        walk = lambda do |x|
          wide.fetch(x) { wide[x] = x.args.map { |y| walk.(y) }.any? | HostImage.float?(x) | !short.(x) }
        end
        keeps = e.leaves(:keep) # those inside of others come first
        return if keeps.any? { |k| walk.(k.args[0]) }

        walk.(e)
        cuts, above, seen = {}.compare_by_identity, 0, {}.compare_by_identity
        cut = lambda do |x|
          next if seen[x]

          seen[x] = true
          if wide[x]
            above += 1
            x.args.each { |y| cut.(y) }
          elsif !%i[const coef load].include?(x.op)
            cuts[x] ||= "g#{cuts.size}"
          end
        end
        cut.(e)
        return unless wide[e] && cuts.size.between?(1, CUTS)

        below, todo = {}.compare_by_identity, cuts.keys
        while (x = todo.pop)
          next if below[x] || %i[const coef load].include?(x.op)

          below[x] = true
          todo.concat(x.op == :keep ? x.args[0, 1] : x.args)
        end
        return unless below.size >= [2 * above, 100].max # (less than that costs more in loads and stores than it gains)

        @kept, lines = {}.compare_by_identity, []
        keeps.each do |k|
          t = HostImage.type(k.lo, k.hi, k.wide)
          lines << "  const #{t} t#{@kept.size} = (#{t})#{code(k.args[0], loads, coefs)};\n"
          @kept[k] = "t#{@kept.size}"
        end
        types = cuts.keys.map { |x| HostImage.type(x.lo, x.hi) }
        # (a loop may have 48 accesses to memory: vec.cpp)
        groups = (0...cuts.size).each_slice([48 - loads.size - coefs.size, 16].min.clamp(1, 16)).to_a
        groups.each_with_index do |group, g|
          sets = group.map { |n| "  u#{n}[at] = (#{types[n]})#{code(cuts.keys[n], loads, coefs)};\n" }
          used = {}.compare_by_identity
          mark = ->(x) { x.leaves(:keep).each { |k| used[k] = true and mark.(k.args[0]) unless used[k] } }
          group.each { |n| (x = cuts.keys[n]).op == :keep ? (used[x] = true and mark.(x.args[0])) : mark.(x) }
          own = keeps.each_with_index.filter_map { |k, i| lines[i] if used[k] }
          out = group.map { |n| "#{types[n]} *restrict u#{n}" }
          (@helpers ||= []) << "static inline __attribute__((always_inline)) void m#{id}_#{g}(#{(params + out + ["int at"]).join(", ")}) {\n#{own.join}#{sets.join}}"
        end
        @got = cuts
        result = code(e, loads, coefs)
        @got = nil
        value = types.each_with_index.map { |t, n| "#{t} g#{n}" }
        @helpers << "static inline __attribute__((always_inline)) #{s.type} h#{id}_0(#{(params + value).join(", ")}) { return (#{s.type})#{result}; }"
        args, place = yield("k", "(at + k)") # in parentheses: an index may be 33 - x, or 2 * x
        out = ["  for (int at = #{a}; at < #{b}; at += 256) {", "    const int n = #{b} - at < 256 ? #{b} - at : 256;"]
        coefs.each_with_index { |c, i| out << "    const #{number(c)} *restrict x#{i} = w#{i} + at;" unless c.axis == 2 }
        types.each_with_index { |t, n| out << "    #{t} u#{n}[256];" }
        groups.each_with_index do |group, g|
          out << "    #pragma GCC ivdep\n    for (int k = 0; k < n; k++) { m#{id}_#{g}(#{(args + group.map { |n| "u#{n}" } + ["k"]).join(", ")}); }"
        end
        out << "    #pragma GCC ivdep\n    for (int k = 0; k < n; k++) { d[#{place}] = h#{id}_0(#{(args + cuts.size.times.map { |n| "u#{n}[k]" }).join(", ")}); }" << "  }"
        out.join("\n")
      end

      # The blocks of a row whose sums are made of products of pairs, which a compiler does not find
      def pairs(s, dot, to)
        c = ["#ifdef IMAGE_PAIRS", "  for (; x + IMAGE_PAIRS <= #{to}; x += IMAGE_PAIRS) {", "    image_pairs lo = image_all32(#{dot.bias}), hi = lo;"]
        dot.terms.each_slice(2) do |(l, k), (m, j)|
          a, b = [l, m].map { |t| t ? "image_#{HostImage.signed(t.arg.stage)}(#{yield(t)})" : "image_all32(0)" }
          c << "    IMAGE_MADD(lo, hi, #{a}, #{b}, #{k}, #{j || 0})"
        end
        c << "    image_put_#{t = HostImage.signed(s)}(#{"(int16_t *)" if t != s.type}(d + x), lo, hi, #{dot.shift}, #{dot.lo}, #{dot.hi});" << "  }" << "#endif"
        c.join("\n")
      end

      # A mask of 0 and 1 is bytes, so that a loop of bytes that is chosen by it stays one of bytes
      def number(coef)
        return coef.wide ? "double" : "float" if coef.list[0].is_a?(Float)
        return "uint8_t" if coef.list.min >= 0 && coef.list.max <= 1

        HostImage.type([coef.list.min, 0].min, [coef.list.max, 256].max)
      end

      # a table that is read inside of an expression
      def lut(e)
        @luts ||= {}
        return if @luts[e.arg]

        @luts[e.arg] = "lut#{@luts.size}"
        @c << (HostImage.float?(e) ? ints(@luts[e.arg], e.arg.map { |v| literal(v, e.wide) }, e.wide ? "double" : "float") : ints(@luts[e.arg], e.arg)).strip
      end

      def fir(s, id)
        f = s.fir
        n = f.cols.size
        from = f.load.arg.stage
        @c << ints("fir#{id}_x", f.cols.flatten).strip
        @c << ints("fir#{id}_k", (f.coefs || [[0]]).flatten).strip.sub("const int ", "const int16_t ")
        size = BYTES[from.type]
        lo, hi = [f.lo || s.lo, s.lo].max, [f.hi || s.hi, s.hi].min
        @c << "static image_fir *fir#{id}_new(void) { return image_fir_new(#{s.w}, #{from.w}, #{f.coefs ? n : 0}, #{size}, fir#{id}_x, fir#{id}_k); }"
        @c << "static void fir#{id}_row(const image_fir *f, #{s.type} *restrict d, const #{from.type} *restrict s) {"
        @c << if f.coefs
                "  IMAGE_FIR(#{s.type}, #{from.type}, #{s.w}, #{from.w}, #{n}, #{f.bias}, #{f.shift}, #{lo}, #{hi}, fir#{id}_x, fir#{id}_k)"
              else
                "  IMAGE_PICK(#{s.type}, #{s.w}, fir#{id}_x)"
              end
        @c << "}"
      end

      # [a, d, f] where e is (a * 65536 + d * f) >> 32 with f of 16 bits: a product of 64 bits, which a vector has no word for,
      # and which is (a + (d >> 16) * f + ((d & 65535) * f >> 16)) >> 16 in 32 bits where the ranges leave no carry out
      def words(e)
        return unless e.op == :shr && e.args[1].op == :const && e.args[1].arg == 32 && !HostImage.float?(e)

        sum = e.args[0]
        return unless sum.op == :add && sum.lo >= -2**46 && sum.hi < 2**46 && sum.args.all? { |x| x.op == :mul }

        whole, part = sum.args
        whole, part = part, whole unless whole.args.any? { |x| x.op == :const && x.arg == 65536 }
        a = whole.args.find { |x| !(x.op == :const && x.arg == 65536) }
        f, d = part.args.partition { |x| x.lo >= 0 && x.hi <= 65535 }
        d += f.drop(1)
        return unless a && whole.args.any? { |x| x.op == :const && x.arg == 65536 } && f[0] && d.size == 1
        return unless a.lo >= -2**30 && a.hi < 2**30 && d[0].lo >= -2**30 && d[0].hi < 2**30

        [a, d[0], f[0]]
      end

      SIGN = { add: "+", sub: "-", mul: "*", and: "&", or: "|", xor: "^", shr: ">>", div: "/" }.freeze

      def literal(v, wide = false) = v.is_a?(Float) ? format(wide ? "%a" : "%af", v) : v.abs >= 2**31 ? "#{v}ll" : v.to_s

      # The type of a value in code of 32-bit lanes (@wide): int32_t for the narrower ones. The ranges are exact (a value that
      # would wrap is refused), so a cast to the narrow type changes nothing, but in a lane of 32 bits it costs two shifts
      def lane(t) = @wide && %w[int8_t uint8_t int16_t uint16_t].include?(t) ? "int32_t" : t

      # whether the loop of e is one of 32-bit lanes anyway: it computes with floats, or a value is made by words()
      def lanes32?(e, seen = {}.compare_by_identity)
        return false if seen[e]

        seen[e] = true
        (HostImage.float?(e) && !e.wide) || !words(e).nil? || e.args.any? { |x| x.is_a?(Expr) && lanes32?(x, seen) }
      end

      # Each operation in the type that holds its operands and its result
      def code(e, loads, coefs)
        return @got[e] if @got&.key?(e)
        if @words && (w = words(e))
          a, d, f = w.map { |x| "(int32_t)(#{code(x, loads, coefs)})" }
          high = "(#{d} >> 16) * #{f} + (int32_t)(((uint32_t)(#{d} & 65535) * (uint32_t)#{f}) >> 16)"
          return "((#{lane(HostImage.type(e.lo, e.hi))})((#{a} + (#{high})) >> 16))"
        end
        case e.op
        when :const then return literal(e.arg, e.wide)
        when :keep then return @kept[e]
        when :coef then return "k#{coefs.index(e.arg)}"
        when :load then return "v#{loads.index { |l| key(l) == key(e) }}"
        end
        a = e.args.map { |x| code(x, loads, coefs) }
        t = lane(HostImage.type([e.lo, *e.args.map(&:lo)].min, [e.hi, *e.args.map(&:hi)].max)) unless [e, *e.args].any? { |x| HostImage.float?(x) }
        case e.op
        when :float, :double # (from int32_t where that holds it: the vectorizer converts no unsigned)
          from = e.args[0]
          "((#{e.op})#{!HostImage.float?(from) && from.lo >= -2**31 && from.hi < 2**31 ? "(int32_t)#{a[0]}" : a[0]})"
        when :trunc
          wide = e.lo < -2**31 || e.hi >= 2**31
          from = e.args[0] # (in range: lo and hi are those of the float; image_held_* says so to the compiler)
          "((#{wide ? "int64_t" : "int32_t"})#{wide || !HostImage.float?(from) || clamped?(from) ? a[0] : "image_held_#{from.wide ? "double" : "float"}(#{a[0]})"})"
        when :fsqrt, :ffloor, :fround then "__builtin_#{{ fsqrt: "sqrt", ffloor: "floor", fround: "rint" }[e.op]}#{"f" unless e.wide}(#{a[0]})"
        when :fmin, :fmax # (the builtin where one is a constant: nfcc makes an instruction of that one, and a call of the others)
          e.args.any? { |x| x.op == :const } ? "__builtin_#{e.op}#{"f" unless e.wide}(#{a.join(", ")})" : "image_#{e.op.to_s[1..]}_#{e.wide ? "double" : "float"}(#{a.join(", ")})"
        when :fadd, :fsub, :fmul, :fdiv then "(#{a.join(" #{SIGN[e.op.to_s[1..].to_sym]} ")})"
        when :min, :max then "image_#{e.op}_#{t}(#{a.join(", ")})"
        when :gt then "(#{a[0]} > #{a[1]})"
        when :eq then "(#{a[0]} == #{a[1]})"
        when :at
          n = e.arg.h * e.arg.w
          if e.arg.type != "uint8_t" || n < 4 then "a#{e.arg.id}[#{a[0]}]"
          elsif (n % 4).zero? then "image_at(a#{e.arg.id}, #{a[0]})"
          else "image_near(a#{e.arg.id}, #{a[0]}, #{n - 4})"
          end
        when :table then "IMAGE_LUT(#{@luts[e.arg]})[#{a[0]}]" # (PRELUDE)
        when :mulh then "((int16_t)(((int32_t)(int16_t)#{a[0]} * (int16_t)#{a[1]}) >> 16))"
        when :sel then chosen(e, a)
        when :high then "((uint16_t)(((uint32_t)(uint16_t)#{a[0]} * #{e.arg}u) >> 16))"
        else
          # (a product of 0s and 1s is their and, of which there are vectors in lanes of bytes)
          sign = e.op == :mul && e.args.all? { |x| x.lo >= 0 && x.hi <= 1 } ? "&" : SIGN[e.op]
          "((#{t})(#{%w[int32_t int64_t].include?(t) ? a.map { |x| "(#{t})#{x}" }.join(" #{sign} ") : a.join(" #{sign} ")}))"
        end
      end

      # Is E a clamp by numbers of int32_t's range, min(max(x, low), high)? nfcc sees the range of that itself: held again it is
      # two instructions more in each lane
      def clamped?(e)
        bound = ->(x) { x.args.any? { |y| y.op == :const && y.lo.to_f.between?(-2.0**31, 2.0**30) } }
        e.op == :fmin && bound.(e) && e.args.any? { |y| y.op == :fmax && bound.(y) }
      end

      # gcc makes branches of a choice in a choice, and then no vectors. So the outer one is made with bits
      def chosen(e, a)
        c, *ends = e.args
        plain = ends.any? { |x| HostImage.float?(x) } || ends.none? { |x| chooses?(x) } || c.lo.negative? || c.hi > 1
        return "(#{a[0]} ? #{a[1]} : #{a[2]})" if plain

        "image_choose_#{HostImage.type(ends.map(&:lo).min, ends.map(&:hi).max)}(#{a.join(", ")})"
      end

      def chooses?(e)
        return e.op == :sel || e.args.any? { |x| chooses?(x) } unless e.op == :keep

        @chooses ||= {}.compare_by_identity
        @chooses.fetch(e) { @chooses[e] = chooses?(e.args[0]) }
      end

      def levels
        @plan.levels.each_with_index do |group, i|
          @c << "static void level#{i}(C *c, int t, int n) {"
          h = group[0].h
          if group[0].kind == :transpose
            @c << "  const int from = (int)((int64_t)((#{h} + 15) / 16) * t / n) * 16, to = (int)((int64_t)((#{h} + 15) / 16) * (t + 1) / n) * 16;"
            group.each do |s|
              @c << "  image_transpose(#{row(s, "0")}, #{pitch(s)}, (const uint8_t *)#{row(s.src, "0")}, #{pitch(s.src)}, from, to < #{h} ? to : #{h}, #{s.w});"
            end
          elsif group[0].kind == :along
            @c << "  const int from = (int)((int64_t)#{h} * t / n), to = (int)((int64_t)#{h} * (t + 1) / n);"
            group.each { |s| along(s) }
          elsif group[0].kind == :down
            group.each { |s| down(s) }
          elsif group[0].kind == :counts
            group.each { |s| counts(s) }
          elsif group[0].kind == :recur_along
            @c << "  const int from = (int)((int64_t)#{h} * t / n), to = (int)((int64_t)#{h} * (t + 1) / n);"
            group.each { |s| recur_along(s) }
          elsif group[0].kind == :recur_down
            group.each { |s| recur_down(s) }
          elsif group[0].kind == :lrec_along
            @c << "  const int from = (int)((int64_t)#{h} * t / n), to = (int)((int64_t)#{h} * (t + 1) / n);"
            group.each { |s| lrec_along(s) }
          elsif group[0].kind == :lrec_down
            group.each { |s| lrec_down(s) }
          elsif group[0].kind == :recur_rows
            group.each { |s| recur_rows(s) }
          elsif group[0].kind == :reach
            group.each { |s| reach(s) }
          elsif group[0].kind == :estdif
            @c << "  const int from = (int)((int64_t)#{h} * t / n), to = (int)((int64_t)#{h} * (t + 1) / n);"
            group.each { |s| estdif(s) }
          else
            @c << if (k = Plan.starts(h)) == 1 then "  const int from = (int)((int64_t)#{h} * t / n), to = (int)((int64_t)#{h} * (t + 1) / n);"
                  else "  const int from = (int)((int64_t)#{h} * t / n) / #{k} * #{k}, to = t + 1 < n ? (int)((int64_t)#{h} * (t + 1) / n) / #{k} * #{k} : #{h};"
                  end
            before(group).each { |s| @c << "  c->n#{s.id} = -1;" }
            @c << "  for (int y = from; y < to; y++) {"
            group.each { |s| @c << "    row#{s.id}(c, y, #{row(s, "y")});" }
            @c << "  }"
          end
          @c << "}\n"
        end
      end

      # the running sum of each row from `from` to `to`
      def along(s)
        step = s.before ? "d[x] = a; a += s[x];" : "a += s[x]; d[x] = a;"
        @c << "  for (int y = from; y < to; y++) {"
        @c << "    const #{s.src.type} *restrict s = #{row(s.src, "y")};"
        @c << "    #{s.type} *restrict d = #{row(s, "y")};"
        @c << "    int32_t a = 0;"
        @c << "    for (int x = 0; x < #{s.w}; x++) { #{step} }"
        @c << "  }"
      end

      # The running sum down the columns, each row from the one above it. The columns are divided among the threads, not the rows,
      # which each need all the rows above
      def down(s)
        blocks = (s.w + 15) / 16
        first = s.before ? "0" : "s[x]"
        @c << "  {"
        @c << "    const int from = (int)((int64_t)#{blocks} * t / n) * 16, end = (int)((int64_t)#{blocks} * (t + 1) / n) * 16, to = end < #{s.w} ? end : #{s.w};"
        @c << "    #{s.type} *restrict d = #{row(s, "0")};"
        @c << "    const #{s.src.type} *restrict s = #{row(s.src, "0")};"
        @c << "    for (int x = from; x < to; x++) d[x] = #{first};"
        @c << "    for (int y = 1; y < #{s.h}; y++) {"
        @c << "      #{s.type} *restrict e = #{row(s, "y")};"
        @c << "      const #{s.type} *restrict p = #{row(s, "y - 1")};"
        @c << "      const #{s.src.type} *restrict q = #{row(s.src, s.before ? "y - 1" : "y")};"
        @c << "      for (int x = from; x < to; x++) e[x] = p[x] + q[x];"
        @c << "    }"
        @c << "  }"
      end

      def recur_table(s) = "  static const int16_t table#{s.id}[8192] = { #{s.table.join(",")} };"

      # each row on its own, a pixel from the one before it
      def recur_along(s)
        @c << recur_table(s)
        @c << "  for (int y = from; y < to; y++) {"
        @c << "    const #{s.src.type} *restrict q = #{row(s.src, "y")};"
        @c << "    #{s.type} *restrict d = #{row(s, "y")};"
        @c << "    int32_t a = q[0];"
        @c << "    d[0] = a;"
        @c << "    for (int x = 1; x < #{s.w}; x++) { const int32_t v = q[x]; a = v + table#{s.id}[(a - v + 65536) >> 4]; d[x] = a; }"
        @c << "  }"
      end

      # a row from the one above it, the columns divided among the threads
      def recur_down(s)
        blocks = (s.w + 15) / 16
        @c << "  {"
        @c << recur_table(s)
        @c << "    const int from = (int)((int64_t)#{blocks} * t / n) * 16, end = (int)((int64_t)#{blocks} * (t + 1) / n) * 16, to = end < #{s.w} ? end : #{s.w};"
        @c << "    #{s.type} *restrict d = #{row(s, "0")};"
        @c << "    const #{s.src.type} *restrict s = #{row(s.src, "0")};"
        @c << "    for (int x = from; x < to; x++) d[x] = s[x];"
        @c << "    for (int y = 1; y < #{s.h}; y++) {"
        @c << "      #{s.type} *restrict e = #{row(s, "y")};"
        @c << "      const #{s.type} *restrict p = #{row(s, "y - 1")};"
        @c << "      const #{s.src.type} *restrict q = #{row(s.src, "y")};"
        @c << "      for (int x = from; x < to; x++) { const int32_t v = q[x]; e[x] = v + table#{s.id}[((int32_t)p[x] - v + 65536) >> 4]; }"
        @c << "    }"
        @c << "  }"
      end

      # r = u + a * r in float32, from 0, along each row or back along it
      def lrec_along(s)
        @c << "  for (int y = from; y < to; y++) {"
        @c << "    const float *restrict u = #{row(s.src, "y")};"
        @c << "    const float *restrict k = #{row(s.also[0], "y")};"
        @c << "    float *restrict d = #{row(s, "y")};"
        @c << "    float a = 0;"
        @c << "    for (int #{s.before ? "x = #{s.w - 1}; x >= 0; x--" : "x = 0; x < #{s.w}; x++"}) { a = u[x] + k[x] * a; d[x] = a; }"
        @c << "  }"
      end

      # the same down the columns or up them, the columns divided among the threads
      def lrec_down(s)
        blocks = (s.w + 15) / 16
        first = s.before ? s.h - 1 : 0
        @c << "  {"
        @c << "    const int from = (int)((int64_t)#{blocks} * t / n) * 16, end = (int)((int64_t)#{blocks} * (t + 1) / n) * 16, to = end < #{s.w} ? end : #{s.w};"
        @c << "    {"
        @c << "      float *restrict d = #{row(s, first.to_s)};"
        @c << "      const float *restrict u = #{row(s.src, first.to_s)};"
        @c << "      for (int x = from; x < to; x++) d[x] = u[x];"
        @c << "    }"
        @c << "    for (int i = 1; i < #{s.h}; i++) {"
        @c << "      const int y = #{s.before ? "#{s.h - 1} - i" : "i"};"
        @c << "      float *restrict d = #{row(s, "y")};"
        @c << "      const float *restrict p = #{row(s, s.before ? "y + 1" : "y - 1")};"
        @c << "      const float *restrict u = #{row(s.src, "y")};"
        @c << "      const float *restrict k = #{row(s.also[0], "y")};"
        @c << "      for (int x = from; x < to; x++) d[x] = u[x] + k[x] * p[x];"
        @c << "    }"
        @c << "  }"
      end

      # vf_dblur.c's rows: each along x from the one before it, so one thread
      def recur_rows(s)
        b0, b1, q, cc = s.table.map { |v| literal(v) }
        xback, yback = s.at
        @c << "  if (t == 0) {"
        @c << "    const float *restrict p = #{row(s.also[0], "0")};"
        @c << "    for (int i = 0; i < #{s.h}; i++) {"
        @c << "      const int y = #{yback ? "#{s.h - 1} - i" : "i"};"
        @c << "      const float *restrict u = #{row(s.src, "y")};"
        @c << "      float *restrict d = #{row(s, "y")};"
        @c << "      float g = #{q} * u[#{xback ? s.w - 1 : 0}] + #{cc} * u[#{xback ? s.w - 1 : 0}];"
        @c << "      for (int #{xback ? "x = #{s.w - 1}; x >= 0; x--" : "x = 0; x < #{s.w}; x++"}) {"
        @c << "        const float f = #{b0} * u[x] + #{b1} * p[x] + g;"
        @c << "        d[x] = f;"
        @c << "        g = #{q} * f + #{cc} * p[x];"
        @c << "      }"
        @c << "      p = d;"
        @c << "    }"
        @c << "  }"
      end

      # src grown within also[0]: a stack of the places that are in, each looked at once. One thread
      def reach(s)
        steps = [[-1, 0], [1, 0], [0, -1], [0, 1]]
        steps += [[-1, -1], [-1, 1], [1, -1], [1, 1]] if s.at
        @c << "  if (t == 0) {"
        @c << "    int32_t *stack = (int32_t *)malloc(#{s.h * s.w} * sizeof(int32_t));"
        @c << "    int top = 0;"
        @c << "    for (int y = 0; y < #{s.h}; y++) {"
        @c << "      const #{s.src.type} *restrict q = #{row(s.src, "y")};"
        @c << "      const #{s.also[0].type} *restrict m = #{row(s.also[0], "y")};"
        @c << "      #{s.type} *restrict d = #{row(s, "y")};"
        @c << "      for (int x = 0; x < #{s.w}; x++) { d[x] = q[x] && m[x]; if (d[x]) stack[top++] = y * #{s.w} + x; }"
        @c << "    }"
        @c << "    while (top) {"
        @c << "      const int32_t p = stack[--top];"
        @c << "      const int py = p / #{s.w}, px = p % #{s.w};"
        steps.each do |dy, dx|
          @c << "      { const int y = py + (#{dy}), x = px + (#{dx});"
          @c << "        if (y >= 0 && y < #{s.h} && x >= 0 && x < #{s.w}) {"
          @c << "          #{s.type} *d = #{row(s, "y")};"
          @c << "          if (!d[x] && (#{row(s.also[0], "y")})[x]) { d[x] = 1; stack[top++] = y * #{s.w} + x; }"
          @c << "        }"
          @c << "      }"
        end
        @c << "    }"
        @c << "    free(stack);"
        @c << "  }"
      end

      # vf_estdif.c's interpolate, line by line: the slope found for a pixel is where the next one looks
      def estdif(s)
        rslope, redge, ecost, mcost, dcost, interp = s.table
        lines = [s.src, *s.also]
        names = %w[pv nx pv2 nx2 pv3 nx3]
        clip = ->(e) { "(#{e} < 0 ? 0 : #{e} > #{s.w - 1} ? #{s.w - 1} : #{e})" }
        @c << "  for (int y = from; y < to; y++) {"
        lines.zip(names).each { |l, name| @c << "    const #{l.type} *restrict #{name} = #{row(l, "y")};" }
        @c << "    #{s.type} *restrict d = #{row(s, "y")};"
        @c << "    int k = 0;"
        @c << "    for (int x = 0; x < #{s.w}; x++) {"
        @c << "      int best = 1 << 30, pick = 0;"
        @c << "      for (int half = abs(k) > #{rslope} ? 0 : 1; half < 2; half++) {"
        @c << "        const int base = half ? k : 0;"
        @c << "        for (int i = -#{rslope}; i <= #{rslope}; i++) {"
        @c << "          const int sl = base + i;"
        @c << "          int sum = 0;"
        @c << "          for (int j = -#{redge}; j <= #{redge}; j++) {"
        @c << "            const int a = x + sl + j, b = x - sl + j, xx = #{clip.("a")}, yy = #{clip.("b")};"
        @c << "            sum += abs(pv[xx] - nx[yy]) + abs(pv2[xx] - pv[yy]) + abs(nx[xx] - nx2[yy]);"
        @c << "          }"
        @c << "          const int u = x + sl, v = x - sl, m = (pv[#{clip.("u")}] + nx[#{clip.("v")}] + 1) >> 1;"
        @c << "          const int cost = #{ecost} * sum + #{mcost} * (abs(pv[x] - m) + abs(nx[x] - m)) + #{dcost} * abs(sl);"
        @c << "          if (best > cost) { best = cost; pick = sl; }"
        @c << "        }"
        @c << "      }"
        @c << "      k = pick;"
        take = lambda do |up, down, times|
          "(#{up}[#{clip.("(x + k * #{times})")}] + #{down}[#{clip.("(x - k * #{times})")}])"
        end
        case interp
        when 0 then @c << "      d[x] = (#{take.("pv", "nx", 1)} + 1) >> 1;"
        when 1
          @c << "      const int v = (9 * #{take.("pv", "nx", 1)} - #{take.("pv2", "nx2", 3)} + 8) >> 4;"
          @c << "      d[x] = v < 0 ? 0 : v > 255 ? 255 : v;"
        else
          @c << "      const int v = (20 * #{take.("pv", "nx", 1)} - 5 * #{take.("pv2", "nx2", 3)} + #{take.("pv3", "nx3", 5)} + 16) >> 5;"
          @c << "      d[x] = v < 0 ? 0 : v > 255 ? 255 : v;"
        end
        @c << "    }"
        @c << "  }"
      end

      # how often each number is in the plane src: one thread, as each adds to any of them
      def counts(s)
        @c << "  if (t == 0) {"
        @c << "    #{s.type} *restrict d = #{row(s, "0")};"
        @c << "    for (int x = 0; x < #{s.w}; x++) d[x] = 0;"
        @c << "    for (int y = 0; y < #{s.src.h}; y++) {"
        @c << "      const #{s.src.type} *restrict q = #{row(s.src, "y")};"
        @c << "      for (int x = 0; x < #{s.src.w}; x++) d[q[x]]++;"
        @c << "    }"
        @c << "  }"
      end

      def before(group)
        seen = {}.compare_by_identity
        visit = ->(s) { @plan.sources(s).each { |p| p.full || seen[p] || (seen[p] = true) && visit.(p) } }
        group.each(&visit)
        seen.keys
      end
    end

    PRELUDE = <<~C
      // Written by scripts/uopgen/targets/host_image.rb.
      #include <stdint.h>
      #include <stdlib.h>
      #include <string.h>
      #if defined(__SSE2__)
      #include <immintrin.h>
      #endif
      #ifdef _OPENMP
      #include <omp.h>
      #endif

      // nfcc and nfcxx (EDG) make a call of each intrinsic, which gcc compiled: the loops in C, which they make vectors of
      // themselves, are far faster (a 5x5 box blur was 200 times). So the intrinsics below are left out for them
      #if defined(__EDG__) && defined(__x86_64__) && defined(__AVX2__) && !defined(NFCXX_NO_GATHER)
      #define IMAGE_TAKE 1 // the reads of 32-bit numbers at computed places are gathers (below)
      #endif
      // A table that is read at computed places. nfcc tests a subscript of an array against its length, and such a test keeps
      // a loop from being a vector loop, so for it the read is through a pointer (the places are within the table, as the
      // graph says). Not for gcc, whose loops of such reads were half as fast
      #ifdef __EDG__
      #define IMAGE_LUT(t) ((t) + 0)
      #else
      #define IMAGE_LUT(t) t
      #endif
      // the loops that resample a row are in asm for them: their instructions (permutations of bytes, vpmaddwd) are none that
      // the vectorizer makes. The value: the bits of a register
      #if defined(__EDG__) && defined(__x86_64__) && defined(__AVX2__) && !defined(NFCXX_NO_FIR_ASM)
      #if defined(__AVX512VBMI__) && defined(__AVX512BW__)
      #define IMAGE_FIR_ASM 512
      #else
      #define IMAGE_FIR_ASM 256
      #endif
      #endif
      #ifdef __EDG__
      #undef __SSE2__
      #undef __AVX2__
      #undef __AVX512BW__
      #undef __AVX512VBMI__
      #endif

      // Pixel i of a plane. As 4 bytes at once, since there are vector instructions that read 32 bits at any places, but none for 8
      #if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
      typedef uint32_t __attribute__((aligned(1), may_alias)) image_any32;
      static inline uint8_t image_at(const uint8_t *a, int32_t i) { return (uint8_t)(((const image_any32 *)a)[i >> 2] >> ((i & 3) * 8)); }
      // where the plane's bytes are no multiple of 4. last: the last place from which 4 can be read
      static inline uint8_t image_near(const uint8_t *a, int32_t i, int32_t last) {
        const int32_t j = i < last ? i : last;
        return (uint8_t)(*(const image_any32 *)(a + j) >> ((i - j) * 8));
      }
      #else
      static inline uint8_t image_at(const uint8_t *a, int32_t i) { return a[i]; }
      static inline uint8_t image_near(const uint8_t *a, int32_t i, int32_t last) { (void)last; return a[i]; }
      #endif

      #ifdef IMAGE_TAKE
      // u[k] = a[o[k]] for k < n. nfcc's vectorizer has no gathers, and 8 lanes at a time would store 8 bytes, which the
      // loop that reads u does not get forwarded: 32 bytes are gathered and stored at once. What is gathered is the
      // aligned words that hold the bytes, so no read leaves the page of its byte.
      // A gather's register is cleared before it: the lanes are merged into it, so it would wait for the last gather.
      static const int32_t image_order[8] __attribute__((aligned(32))) = {0, 4, 1, 5, 2, 6, 3, 7};
      #define IMAGE_GATHER(at, to) \\
        "vpaddd " #at "(%1), %%ymm5, %%ymm0\\n\\t" "vpandn %%ymm0, %%ymm4, %%ymm1\\n\\t" \\
        "vpcmpeqd %%ymm6, %%ymm6, %%ymm6\\n\\t" "vpxor " to ", " to ", " to "\\n\\t" \\
        "vpgatherdd %%ymm6, (%3,%%ymm1,1), " to "\\n\\t" \\
        "vpand %%ymm4, %%ymm0, %%ymm0\\n\\t" "vpslld $3, %%ymm0, %%ymm0\\n\\t" \\
        "vpsrlvd %%ymm0, " to ", " to "\\n\\t" "vpand %%ymm7, " to ", " to "\\n\\t"
      static void image_take(uint8_t *u, const uint8_t *a, const int32_t *o, int n) {
        const uint8_t *base = (const uint8_t *)((uintptr_t)a & ~(uintptr_t)3);
        const int32_t odd = (int32_t)((uintptr_t)a & 3);
        const int k = n & ~31;
        if (k) { // the loop is in the asm: nfcc enters each asm as a call
          uint8_t *to = u;
          const int32_t *from = o;
          long left = k;
          __asm__ volatile("vmovd %4, %%xmm5\\n\\t" "vpbroadcastd %%xmm5, %%ymm5\\n\\t" "vpcmpeqd %%ymm6, %%ymm6, %%ymm6\\n\\t"
                           "vpsrld $30, %%ymm6, %%ymm4\\n\\t" "vpsrld $24, %%ymm6, %%ymm7\\n\\t" "vmovdqa %5, %%ymm9\\n\\t"
                           "1:\\n\\t"
                           IMAGE_GATHER(0, "%%ymm2") IMAGE_GATHER(32, "%%ymm3") "vpackusdw %%ymm3, %%ymm2, %%ymm8\\n\\t"
                           IMAGE_GATHER(64, "%%ymm2") IMAGE_GATHER(96, "%%ymm3") "vpackusdw %%ymm3, %%ymm2, %%ymm2\\n\\t"
                           "vpackuswb %%ymm2, %%ymm8, %%ymm2\\n\\t" "vpermd %%ymm2, %%ymm9, %%ymm2\\n\\t"
                           "vmovdqu %%ymm2, (%0)\\n\\t" "addq $32, %0\\n\\t" "addq $128, %1\\n\\t" "subq $32, %2\\n\\t" "jnz 1b\\n\\t" "vzeroupper"
                           : "+r"(to), "+r"(from), "+r"(left) : "r"(base), "r"(odd), "m"(image_order)
                           // (vzeroupper, or the scalar SSE code after this runs at half speed; it clears the upper halves of all 16)
                           : "memory", "cc", "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7", "xmm8", "xmm9",
                             "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15");
        }
        for (int j = k; j < n; j++) u[j] = a[o[j]];
      }
      // the same without gathers. One table to a loop, which nfcc unrolls
      static void image_pick(uint8_t *u, const uint8_t *a, const int32_t *o, int n) {
        for (int j = 0; j < n; j++) u[j] = a[o[j]];
      }
      // What the rows call for the bytes: scalar reads. The gathers were 10% faster on one Xeon and 2x slower on another, so
      // they are asked for with -DNFCXX_GATHER
      #ifdef NFCXX_GATHER
      #define IMAGE_BYTES image_take
      #else
      #define IMAGE_BYTES image_pick
      #endif
      #endif

      // t[k] = from[o[k]] for k < n: a table of 32-bit numbers (int or float) read at computed places
      #ifdef __EDG__
      static void image_words(void *t, const void *from, const int32_t *o, int n) {
        int k = 0;
      #ifdef IMAGE_TAKE
        k = n & ~7;
        if (k) {
          char *to = (char *)t;
          const int32_t *at = o;
          long left = k;
          __asm__ volatile("1:\\n\\t" "vmovdqu (%1), %%ymm0\\n\\t" "vpcmpeqd %%ymm1, %%ymm1, %%ymm1\\n\\t"
                           "vpxor %%ymm2, %%ymm2, %%ymm2\\n\\t" "vpgatherdd %%ymm1, (%3,%%ymm0,4), %%ymm2\\n\\t" "vmovdqu %%ymm2, (%0)\\n\\t"
                           "addq $32, %0\\n\\t" "addq $32, %1\\n\\t" "subq $8, %2\\n\\t" "jnz 1b\\n\\t" "vzeroupper"
                           : "+r"(to), "+r"(at), "+r"(left) : "r"(from) : "memory", "cc", "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5",
                             "xmm6", "xmm7", "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15");
        }
      #endif
        for (; k < n; k++) __builtin_memcpy((char *)t + 4 * k, (const char *)from + 4 * (long)o[k], 4);
      }
      #endif

      #define EXTREMES(T) \\
        static inline T image_choose_##T(int c, T a, T b) { return (T)(b ^ ((a ^ b) & -(T)c)); } \\
        static inline T image_min_##T(T a, T b) { return a < b ? a : b; } \\
        static inline T image_max_##T(T a, T b) { return a > b ? a : b; }
      EXTREMES(uint8_t) EXTREMES(int8_t) EXTREMES(uint16_t) EXTREMES(int16_t) EXTREMES(int32_t) EXTREMES(int64_t)
      // fmin and fmax. nfcc calls libm for the builtins, which keeps a loop from being a vector loop: there they are choices,
      // with the same result for a NaN (the other number)
      #ifdef __EDG__
      static inline float image_min_float(float a, float b) { return a < b || b != b ? a : b; }
      static inline float image_max_float(float a, float b) { return a > b || b != b ? a : b; }
      static inline double image_min_double(double a, double b) { return a < b || b != b ? a : b; }
      static inline double image_max_double(double a, double b) { return a > b || b != b ? a : b; }
      #else
      static inline float image_min_float(float a, float b) { return __builtin_fminf(a, b); }
      static inline float image_max_float(float a, float b) { return __builtin_fmaxf(a, b); }
      static inline double image_min_double(double a, double b) { return __builtin_fmin(a, b); }
      static inline double image_max_double(double a, double b) { return __builtin_fmax(a, b); }
      #endif
      // A float whose conversion to int32_t is in range. nfcc checks each conversion, and the check keeps a loop from being a
      // vector loop unless the value is seen to be in range.
      #ifdef __EDG__
      static inline float image_held_float(float x) { return __builtin_fminf(__builtin_fmaxf(x, -0x1p31f), 0x1.fffffep30f); }
      static inline double image_held_double(double x) { return __builtin_fmin(__builtin_fmax(x, -0x1p31), 0x1.fffffffcp30); }
      #else
      #define image_held_float(x) (x)
      #define image_held_double(x) (x)
      #endif

      // Sums of products of pairs. A block is the 16-bit numbers of one register; lo and hi: the sums of its halves, as unpack makes them
      #if defined(__AVX512BW__)
      #define IMAGE_PAIRS 32
      typedef __m512i image_pairs;
      #define image_all32(k) _mm512_set1_epi32(k)
      #define image_uint8_t(p) _mm512_cvtepu8_epi16(_mm256_loadu_si256((const __m256i *)(p)))
      #define image_int16_t(p) _mm512_loadu_si512(p)
      #define IMAGE_OP(op) _mm512_##op
      static inline void image_put_int16_t(int16_t *d, __m512i lo, __m512i hi, int s, int a, int b) {
        const __m512i v = _mm512_packs_epi32(_mm512_srai_epi32(lo, s), _mm512_srai_epi32(hi, s));
        _mm512_storeu_si512(d, _mm512_min_epi16(_mm512_max_epi16(v, _mm512_set1_epi16(a)), _mm512_set1_epi16(b)));
      }
      static inline void image_put_uint8_t(uint8_t *d, __m512i lo, __m512i hi, int s, int a, int b) {
        const __m512i v = _mm512_packs_epi32(_mm512_srai_epi32(lo, s), _mm512_srai_epi32(hi, s));
        _mm256_storeu_si256((__m256i *)d, _mm512_cvtepi16_epi8(_mm512_min_epi16(_mm512_max_epi16(v, _mm512_set1_epi16(a)), _mm512_set1_epi16(b))));
      }
      #elif defined(__AVX2__)
      #define IMAGE_PAIRS 16
      typedef __m256i image_pairs;
      #define image_all32(k) _mm256_set1_epi32(k)
      #define image_uint8_t(p) _mm256_cvtepu8_epi16(_mm_loadu_si128((const __m128i *)(p)))
      #define image_int16_t(p) _mm256_loadu_si256((const __m256i *)(p))
      #define IMAGE_OP(op) _mm256_##op
      static inline __m256i image_cut(__m256i lo, __m256i hi, int s, int a, int b) {
        const __m256i v = _mm256_packs_epi32(_mm256_srai_epi32(lo, s), _mm256_srai_epi32(hi, s));
        return _mm256_min_epi16(_mm256_max_epi16(v, _mm256_set1_epi16(a)), _mm256_set1_epi16(b));
      }
      static inline void image_put_int16_t(int16_t *d, __m256i lo, __m256i hi, int s, int a, int b) {
        _mm256_storeu_si256((__m256i *)d, image_cut(lo, hi, s, a, b));
      }
      static inline void image_put_uint8_t(uint8_t *d, __m256i lo, __m256i hi, int s, int a, int b) {
        const __m256i v = image_cut(lo, hi, s, a, b);
        _mm_storeu_si128((__m128i *)d, _mm_packus_epi16(_mm256_castsi256_si128(v), _mm256_extracti128_si256(v, 1)));
      }
      #endif
      #ifdef IMAGE_PAIRS
      #define IMAGE_MADD(LO, HI, A, B, J, K) { const image_pairs a_ = A, b_ = B, k_ = image_all32((int)(((uint32_t)(uint16_t)(K) << 16) | (uint16_t)(J))); \\
        LO = IMAGE_OP(add_epi32)(LO, IMAGE_OP(madd_epi16)(IMAGE_OP(unpacklo_epi16)(a_, b_), k_)); \\
        HI = IMAGE_OP(add_epi32)(HI, IMAGE_OP(madd_epi16)(IMAGE_OP(unpackhi_epi16)(a_, b_), k_)); }
      #endif

      #if defined(IMAGE_FIR_ASM) && IMAGE_FIR_ASM == 512
      // the loop below for nfcc, 64 bytes a step: a permutation of the lower half of the table and one of the upper, and by each
      // byte's top bit one of the two
      static inline void image_table_asm(uint8_t *d, const uint8_t *s, const uint8_t *t, long n) {
        __asm__ volatile("vmovdqu64 (%3), %%zmm1\\n\\t" "vmovdqu64 64(%3), %%zmm2\\n\\t" "vmovdqu64 128(%3), %%zmm3\\n\\t"
          "vmovdqu64 192(%3), %%zmm4\\n\\t"
          "1:\\n\\t"
          "vmovdqu64 (%1), %%zmm0\\n\\t" "vmovdqa64 %%zmm0, %%zmm5\\n\\t" "vpermi2b %%zmm2, %%zmm1, %%zmm5\\n\\t"
          "vpmovb2m %%zmm0, %%k1\\n\\t" "vpmovm2b %%k1, %%zmm6\\n\\t" "vpermi2b %%zmm4, %%zmm3, %%zmm0\\n\\t"
          "vpternlogd $0xca, %%zmm5, %%zmm0, %%zmm6\\n\\t"
          "vmovdqu64 %%zmm6, (%0)\\n\\t" "addq $64, %0\\n\\t" "addq $64, %1\\n\\t" "subq $64, %2\\n\\t" "jnz 1b\\n\\t" "vzeroupper"
          : "+r"(d), "+r"(s), "+r"(n) : "r"(t) : "memory", "cc", "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7",
            "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15");
      }
      #endif
      static inline void image_table(uint8_t *restrict d, const uint8_t *restrict s, const uint8_t *t, int n) {
        int x = 0;
      #if defined(IMAGE_FIR_ASM) && IMAGE_FIR_ASM == 512
        x = n & ~63;
        if (x) image_table_asm(d, s, t, x);
        for (; x < n; x++) d[x] = t[s[x]];
      #elif defined(__AVX512VBMI__) && defined(__AVX512BW__)
        const __m512i a = _mm512_load_si512(t), b = _mm512_load_si512(t + 64), e = _mm512_load_si512(t + 128), f = _mm512_load_si512(t + 192);
        for (; x < n; x += 64) {
          const __mmask64 m = n - x >= 64 ? ~0ull : ~0ull >> (64 - (n - x));
          const __m512i i = _mm512_maskz_loadu_epi8(m, s + x);
          _mm512_mask_storeu_epi8(d + x, m, _mm512_mask_blend_epi8(_mm512_movepi8_mask(i), _mm512_permutex2var_epi8(a, i, b), _mm512_permutex2var_epi8(e, i, f)));
        }
      #elif defined(__AVX2__)
        __m256i q[16];
        for (int k = 0; k < 16; k++) q[k] = _mm256_broadcastsi128_si256(_mm_load_si128((const __m128i *)(t + 16 * k)));
        // the 16 bytes of table k are taken where the upper half of the index is k: past them pshufb gives 0
        for (; x + 32 <= n; x += 32) {
          __m256i i = _mm256_loadu_si256((const __m256i *)(s + x)), r = _mm256_setzero_si256();
          for (int k = 0; k < 16; k++) {
            r = _mm256_or_si256(r, _mm256_shuffle_epi8(q[k], _mm256_adds_epu8(i, _mm256_set1_epi8(0x70))));
            i = _mm256_sub_epi8(i, _mm256_set1_epi8(16));
          }
          _mm256_storeu_si256((__m256i *)(d + x), r);
        }
      #endif
        for (; x < n; x++) d[x] = t[s[x]];
      }

      #ifdef IMAGE_FIR_ASM
      // the 16x16 block of the loop below: row k of d is byte k of 16 rows of s
      static inline void image_transpose_block(uint8_t *d, int64_t dp, const uint8_t *s, int64_t sp) {
        __asm__ volatile(
        "vmovdqu (%0), %%xmm0\\n\\t" "vmovdqu (%0,%2), %%xmm1\\n\\t"
        "vmovdqu (%0,%2,2), %%xmm2\\n\\t" "vmovdqu (%0,%3), %%xmm3\\n\\t"
        "leaq (%0,%2,4), %0\\n\\t" "vmovdqu (%0), %%xmm4\\n\\t"
        "vmovdqu (%0,%2), %%xmm5\\n\\t" "vmovdqu (%0,%2,2), %%xmm6\\n\\t"
        "vmovdqu (%0,%3), %%xmm7\\n\\t" "leaq (%0,%2,4), %0\\n\\t"
        "vinserti128 $1, (%0), %%ymm0, %%ymm0\\n\\t" "vinserti128 $1, (%0,%2), %%ymm1, %%ymm1\\n\\t"
        "vinserti128 $1, (%0,%2,2), %%ymm2, %%ymm2\\n\\t" "vinserti128 $1, (%0,%3), %%ymm3, %%ymm3\\n\\t"
        "leaq (%0,%2,4), %0\\n\\t" "vinserti128 $1, (%0), %%ymm4, %%ymm4\\n\\t"
        "vinserti128 $1, (%0,%2), %%ymm5, %%ymm5\\n\\t" "vinserti128 $1, (%0,%2,2), %%ymm6, %%ymm6\\n\\t"
        "vinserti128 $1, (%0,%3), %%ymm7, %%ymm7\\n\\t" "vpunpcklbw %%ymm1, %%ymm0, %%ymm8\\n\\t"
        "vpunpckhbw %%ymm1, %%ymm0, %%ymm12\\n\\t" "vpunpcklbw %%ymm3, %%ymm2, %%ymm9\\n\\t"
        "vpunpckhbw %%ymm3, %%ymm2, %%ymm13\\n\\t" "vpunpcklbw %%ymm5, %%ymm4, %%ymm10\\n\\t"
        "vpunpckhbw %%ymm5, %%ymm4, %%ymm14\\n\\t" "vpunpcklbw %%ymm7, %%ymm6, %%ymm11\\n\\t"
        "vpunpckhbw %%ymm7, %%ymm6, %%ymm15\\n\\t" "vpunpcklwd %%ymm9, %%ymm8, %%ymm0\\n\\t"
        "vpunpckhwd %%ymm9, %%ymm8, %%ymm1\\n\\t" "vpunpcklwd %%ymm11, %%ymm10, %%ymm2\\n\\t"
        "vpunpckhwd %%ymm11, %%ymm10, %%ymm3\\n\\t" "vpunpcklwd %%ymm13, %%ymm12, %%ymm4\\n\\t"
        "vpunpckhwd %%ymm13, %%ymm12, %%ymm5\\n\\t" "vpunpcklwd %%ymm15, %%ymm14, %%ymm6\\n\\t"
        "vpunpckhwd %%ymm15, %%ymm14, %%ymm7\\n\\t" "vpunpckldq %%ymm2, %%ymm0, %%ymm8\\n\\t"
        "vpunpckhdq %%ymm2, %%ymm0, %%ymm9\\n\\t" "vpunpckldq %%ymm3, %%ymm1, %%ymm10\\n\\t"
        "vpunpckhdq %%ymm3, %%ymm1, %%ymm11\\n\\t" "vpunpckldq %%ymm6, %%ymm4, %%ymm12\\n\\t"
        "vpunpckhdq %%ymm6, %%ymm4, %%ymm13\\n\\t" "vpunpckldq %%ymm7, %%ymm5, %%ymm14\\n\\t"
        "vpunpckhdq %%ymm7, %%ymm5, %%ymm15\\n\\t" "vpermq $0xd8, %%ymm8, %%ymm8\\n\\t"
        "vmovdqu %%xmm8, (%1)\\n\\t" "vextracti128 $1, %%ymm8, (%1,%4)\\n\\t" "vpermq $0xd8, %%ymm9, %%ymm9\\n\\t"
        "vmovdqu %%xmm9, (%1,%4,2)\\n\\t" "vextracti128 $1, %%ymm9, (%1,%5)\\n\\t" "leaq (%1,%4,4), %1\\n\\t"
        "vpermq $0xd8, %%ymm10, %%ymm10\\n\\t" "vmovdqu %%xmm10, (%1)\\n\\t" "vextracti128 $1, %%ymm10, (%1,%4)\\n\\t"
        "vpermq $0xd8, %%ymm11, %%ymm11\\n\\t" "vmovdqu %%xmm11, (%1,%4,2)\\n\\t" "vextracti128 $1, %%ymm11, (%1,%5)\\n\\t"
        "leaq (%1,%4,4), %1\\n\\t" "vpermq $0xd8, %%ymm12, %%ymm12\\n\\t"
        "vmovdqu %%xmm12, (%1)\\n\\t" "vextracti128 $1, %%ymm12, (%1,%4)\\n\\t" "vpermq $0xd8, %%ymm13, %%ymm13\\n\\t"
        "vmovdqu %%xmm13, (%1,%4,2)\\n\\t" "vextracti128 $1, %%ymm13, (%1,%5)\\n\\t" "leaq (%1,%4,4), %1\\n\\t"
        "vpermq $0xd8, %%ymm14, %%ymm14\\n\\t" "vmovdqu %%xmm14, (%1)\\n\\t" "vextracti128 $1, %%ymm14, (%1,%4)\\n\\t"
        "vpermq $0xd8, %%ymm15, %%ymm15\\n\\t" "vmovdqu %%xmm15, (%1,%4,2)\\n\\t" "vextracti128 $1, %%ymm15, (%1,%5)\\n\\t"
        "leaq (%1,%4,4), %1\\n\\t"
        "vzeroupper"
        : "+r"(s), "+r"(d) : "r"(sp), "r"(3 * sp), "r"(dp), "r"(3 * dp) : "memory", "xmm0", "xmm1", "xmm2", "xmm3", "xmm4",
          "xmm5", "xmm6", "xmm7", "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15");
      }
      #endif

      // rows from..to of d, w pixels each, are columns of s
      static inline void image_transpose(uint8_t *restrict d, int dp, const uint8_t *restrict s, int sp, int from, int to, int w) {
        for (int y = from; y < to; y += 16) {
          int x = 0;
      #if defined(__SSE2__)
          for (; y + 16 <= to && x + 16 <= w; x += 16) {
            __m128i a[16], b[16];
            for (int k = 0; k < 16; k++) a[k] = _mm_loadu_si128((const __m128i *)(s + (int64_t)(x + k) * sp + y));
            for (int r = 0; r < 4; r++) {
              for (int k = 0; k < 8; k++) b[2 * k] = _mm_unpacklo_epi8(a[k], a[k + 8]), b[2 * k + 1] = _mm_unpackhi_epi8(a[k], a[k + 8]);
              memcpy(a, b, sizeof a);
            }
            for (int k = 0; k < 16; k++) _mm_storeu_si128((__m128i *)(d + (int64_t)(y + k) * dp + x), a[k]);
          }
      #elif defined(IMAGE_FIR_ASM)
          for (; y + 16 <= to && x + 16 <= w; x += 16) image_transpose_block(d + (int64_t)y * dp + x, dp, s + (int64_t)x * sp + y, sp);
      #endif
          for (int v = y; v < to && v < y + 16; v++)
            for (int u = x; u < w; u++) d[(int64_t)v * dp + u] = s[(int64_t)u * sp + v];
        }
      }

    C

    # Resampling a row. A block is the numbers of one vector of 32 bits; for each two of the sum's pixels a permutation brings them
    # from a window of the row to where one product takes them. A block whose pixels are too far apart for that is done one by one
    FIR = <<~'C'
      #if defined(IMAGE_FIR_ASM) ? IMAGE_FIR_ASM == 512 : defined(__AVX512VBMI__) && defined(__AVX512BW__)
      #define IMAGE_LANES 16
      #define IMAGE_WINDOW 64
      #define IMAGE_REACH 128
      #elif defined(IMAGE_FIR_ASM) || defined(__AVX2__)
      #define IMAGE_LANES 4
      #define IMAGE_WINDOW 16
      #define IMAGE_REACH 32 // (a pick reads two windows: every second byte of 32)
      #endif
      // at: the first byte of the windows, -1: none. which: the bytes in it. k: the weights
      typedef struct { int pairs; int32_t *at; uint8_t *which; int16_t *k; } image_fir;

      // n: the numbers of a sum, 0: each is one pixel; size: the bytes of a pixel
      static image_fir *image_fir_new(int w, int from, int n, int size, const int *x, const int16_t *k) {
      #ifndef IMAGE_LANES
        (void)w; (void)from; (void)n; (void)size; (void)x; (void)k;
        return calloc(1, sizeof(image_fir));
      #else
        const int lanes = n ? IMAGE_LANES : IMAGE_WINDOW / size, pairs = n ? (n + 1) / 2 : 1, blocks = (w + lanes - 1) / lanes, wide = IMAGE_WINDOW,
                  reach = n ? wide : IMAGE_REACH;
        const size_t head = (sizeof(image_fir) + 63) / 64 * 64, parts = (size_t)blocks * pairs, ats = (parts * 4 * 4 + 63) / 64 * 64;
        char *m = aligned_alloc(64, head + ats + (parts * wide * 2 + 63) / 64 * 64);
        if (!m) return 0;
        memset(m, 0, head + ats + (parts * wide * 2 + 63) / 64 * 64);
        image_fir *f = (image_fir *)m;
        f->pairs = pairs; f->at = (int32_t *)(m + head); f->which = (uint8_t *)(m + head + ats); f->k = (int16_t *)(f->which + parts * wide);
        for (int b = 0; b < blocks; b++)
          for (int p = 0; p < pairs; p++) {
            const size_t i = (size_t)b * pairs + p;
            int lo = from, hi = 0;
            for (int j = 0; j < (n ? 2 : 1); j++)
              for (int l = 0; l < lanes && b * lanes + l < w; l++) {
                const int t = 2 * p + j, c = b * lanes + l;
                if (t >= n && n) continue;
                if (n && !k[t * w + c]) continue;
                if (x[t * w + c] < lo) lo = x[t * w + c];
                if (x[t * w + c] > hi) hi = x[t * w + c];
              }
            if (lo > hi) lo = hi = 0;
            if (lo * size > from * size - reach) lo = from - reach / size;
            f->at[i] = lo < 0 || (hi - lo + 1) * size > reach || (b + 1) * lanes > w ? -1 : lo;
            if (f->at[i] < 0) { f->at[(size_t)b * pairs] = -1; continue; }
            for (int l = 0; l < lanes; l++)
              for (int j = 0; j < (n ? 2 : 1); j++) {
                const int t = 2 * p + j, c = b * lanes + l;
                const int used = !n || (t < n && k[t * w + c]);
                const int at = used ? x[t * w + c] - lo : 0;
                if (!n) for (int q = 0; q < size; q++) f->which[i * wide + l * size + q] = (uint8_t)(at * size + q);
                else {
                  // the upper byte of an 8-bit pixel is cleared by a mask, or by an index that pshufb takes for 0
                  f->which[i * wide + 4 * l + 2 * j] = (uint8_t)(at * size);
                  f->which[i * wide + 4 * l + 2 * j + 1] = size == 2 ? (uint8_t)(at * 2 + 1) : 0x80;
                  f->k[i * (wide / 2) + 2 * l + j] = used ? k[t * w + c] : 0;
                }
              }
          }
        return f;
      #endif
      }

      #define IMAGE_ONE(D, W, N, BIAS, SHIFT, LO, HI, X, K) { \
          int32_t v = (BIAS); \
          for (int j = 0; j < (N); j++) v += (int32_t)(K)[j * (W) + x] * s[(X)[j * (W) + x]]; \
          v >>= (SHIFT); v = v < (LO) ? (LO) : v; d[x] = (D)(v > (HI) ? (HI) : v); }

      #ifdef IMAGE_FIR_ASM
      // What a run of blocks takes, read by the asm at these offsets. to, at, which, k: of the next block, advanced by it
      typedef struct {
        void *to; const int32_t *at; const uint8_t *which; const int16_t *k; const void *from;
        long blocks, pairs, out; // out: the bytes of a number that is written
        int32_t bias, shift, lo, hi, keep, unused;
        long scale; // the bytes of a number that is read: at counts numbers
        uint8_t low[32]; // 256: where pshufb takes the written bytes of each 32-bit number from
      } image_run_of;
      // Blocks in a row that have windows: 16 pixels each (512), or two blocks of 4 pixels, one in each half of a register (256)
      static void image_fir_asm(image_run_of *r) {
      #if IMAGE_FIR_ASM == 512
        __asm__ volatile(
          "movq 0(%0), %%rdi\n\t" "movq 8(%0), %%rsi\n\t" "movq 16(%0), %%r8\n\t" "movq 24(%0), %%r9\n\t" "movq 32(%0), %%r10\n\t"
          "movq 40(%0), %%r11\n\t" "movq 48(%0), %%rdx\n\t"
          "vpbroadcastd 64(%0), %%zmm2\n\t" "vmovd 68(%0), %%xmm3\n\t" "vpbroadcastd 72(%0), %%zmm4\n\t"
          "vpbroadcastd 76(%0), %%zmm5\n\t" "vpbroadcastd 80(%0), %%zmm6\n\t"
          "1:\n\t" "vmovdqa64 %%zmm2, %%zmm0\n\t" "xorq %%rcx, %%rcx\n\t"
          "2:\n\t" "movslq (%%rsi,%%rcx,4), %%rax\n\t" "imulq 88(%0), %%rax\n\t" "vmovdqu64 (%%r10,%%rax), %%zmm7\n\t"
          "vmovdqa64 (%%r8), %%zmm1\n\t" "vpermb %%zmm7, %%zmm1, %%zmm1\n\t" "vpandd %%zmm6, %%zmm1, %%zmm1\n\t"
          "vpmaddwd (%%r9), %%zmm1, %%zmm1\n\t" "vpaddd %%zmm1, %%zmm0, %%zmm0\n\t"
          "addq $64, %%r8\n\t" "addq $64, %%r9\n\t" "incq %%rcx\n\t" "cmpq %%rdx, %%rcx\n\t" "jl 2b\n\t"
          "vpsrad %%xmm3, %%zmm0, %%zmm0\n\t" "vpmaxsd %%zmm4, %%zmm0, %%zmm0\n\t" "vpminsd %%zmm5, %%zmm0, %%zmm0\n\t"
          "cmpq $2, 56(%0)\n\t" "je 4f\n\t" "jg 5f\n\t"
          "vpmovdb %%zmm0, (%%rdi)\n\t" "addq $16, %%rdi\n\t" "jmp 6f\n\t"
          "4:\n\t" "vpmovdw %%zmm0, (%%rdi)\n\t" "addq $32, %%rdi\n\t" "jmp 6f\n\t"
          "5:\n\t" "vmovdqu64 %%zmm0, (%%rdi)\n\t" "addq $64, %%rdi\n\t"
          "6:\n\t" "leaq (%%rsi,%%rdx,4), %%rsi\n\t" "decq %%r11\n\t" "jnz 1b\n\t" "vzeroupper"
          : : "r"(r) : "memory", "cc", "rax", "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11",
                       "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7",
                       "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15");
      #else
        __asm__ volatile(
          "movq 0(%0), %%rdi\n\t" "movq 8(%0), %%rsi\n\t" "movq 16(%0), %%r8\n\t" "movq 24(%0), %%r9\n\t" "movq 32(%0), %%r10\n\t"
          "movq 40(%0), %%r11\n\t" "movq 48(%0), %%rdx\n\t"
          "vpbroadcastd 64(%0), %%ymm2\n\t" "vmovd 68(%0), %%xmm3\n\t" "vpbroadcastd 72(%0), %%ymm4\n\t"
          "vpbroadcastd 76(%0), %%ymm5\n\t" "vmovdqu 96(%0), %%ymm6\n\t"
          "1:\n\t" "vmovdqa %%ymm2, %%ymm0\n\t" "xorq %%rcx, %%rcx\n\t"
          // the second block's window, permutation and weights are pairs numbers, windows and 16-byte rows further
          "2:\n\t" "movslq (%%rsi,%%rcx,4), %%rax\n\t" "imulq 88(%0), %%rax\n\t" "vmovdqu (%%r10,%%rax), %%xmm7\n\t"
          "leaq (%%rsi,%%rdx,4), %%rax\n\t" "movslq (%%rax,%%rcx,4), %%rax\n\t" "imulq 88(%0), %%rax\n\t" "vinserti128 $1, (%%r10,%%rax), %%ymm7, %%ymm7\n\t"
          "movq %%rdx, %%rax\n\t" "shlq $4, %%rax\n\t"
          "vmovdqa (%%r8), %%xmm1\n\t" "vinserti128 $1, (%%r8,%%rax), %%ymm1, %%ymm1\n\t" "vpshufb %%ymm1, %%ymm7, %%ymm7\n\t"
          "vmovdqa (%%r9), %%xmm1\n\t" "vinserti128 $1, (%%r9,%%rax), %%ymm1, %%ymm1\n\t"
          "vpmaddwd %%ymm1, %%ymm7, %%ymm7\n\t" "vpaddd %%ymm7, %%ymm0, %%ymm0\n\t"
          "addq $16, %%r8\n\t" "addq $16, %%r9\n\t" "incq %%rcx\n\t" "cmpq %%rdx, %%rcx\n\t" "jl 2b\n\t"
          "vpsrad %%xmm3, %%ymm0, %%ymm0\n\t" "vpmaxsd %%ymm4, %%ymm0, %%ymm0\n\t" "vpminsd %%ymm5, %%ymm0, %%ymm0\n\t"
          "cmpq $2, 56(%0)\n\t" "je 4f\n\t" "jg 5f\n\t"
          "vpshufb %%ymm6, %%ymm0, %%ymm0\n\t" "vextracti128 $1, %%ymm0, %%xmm1\n\t" "vpunpckldq %%xmm1, %%xmm0, %%xmm0\n\t"
          "vmovq %%xmm0, (%%rdi)\n\t" "addq $8, %%rdi\n\t" "jmp 6f\n\t"
          "4:\n\t" "vpshufb %%ymm6, %%ymm0, %%ymm0\n\t" "vpermq $8, %%ymm0, %%ymm0\n\t" "vmovdqu %%xmm0, (%%rdi)\n\t"
          "addq $16, %%rdi\n\t" "jmp 6f\n\t"
          "5:\n\t" "vmovdqu %%ymm0, (%%rdi)\n\t" "addq $32, %%rdi\n\t"
          // the pointers are at the second block's rows now: past them
          "6:\n\t" "movq %%rdx, %%rax\n\t" "shlq $4, %%rax\n\t" "addq %%rax, %%r8\n\t" "addq %%rax, %%r9\n\t"
          "leaq (%%rsi,%%rdx,8), %%rsi\n\t" "decq %%r11\n\t" "jnz 1b\n\t" "vzeroupper"
          : : "r"(r) : "memory", "cc", "rax", "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11",
                       "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7",
                       "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15");
      #endif
      }
      // whether the pixels from x on, step of them, are a run's: all are in the row, and each of their blocks has windows
      static inline int image_fir_has(const int32_t *at, int q, int x, int w, int step) {
        return x + step <= w && at[0] >= 0 && (step != 8 || IMAGE_LANES == 16 || at[q] >= 0);
      }
      #define IMAGE_FIR(D, S, W, FROM, N, BIAS, SHIFT, LO, HI, X, K) { \
          const int q = f->pairs, step = IMAGE_LANES == 16 ? 16 : 8, parts = step / IMAGE_LANES * q; \
          image_run_of r = { 0, 0, 0, 0, s, 0, q, sizeof(D), (BIAS), (SHIFT), (LO), (HI), sizeof(S) == 1 ? 0x00ff00ff : -1, 0, sizeof(S), {0} }; \
          for (int i = 0; i < 32; i++) r.low[i] = sizeof(D) == 1 ? (i % 16 < 4 ? i % 16 * 4 : 0x80) : (i % 16 < 8 ? i % 16 / 2 * 4 + i % 2 : 0x80); \
          for (int x = 0, p = 0; x < (W);) { \
            int n = 0; \
            while (sizeof(S) <= 2 && sizeof(D) <= 4 && image_fir_has(f->at + p + (size_t)n * parts, q, x + n * step, (W), step)) n++; \
            if (!n) { const int e = x + step < (W) ? x + step : (W); for (; x < e; x++) IMAGE_ONE(D, W, N, BIAS, SHIFT, LO, HI, X, K) p += parts; continue; } \
            r.to = d + x; r.at = f->at + p; r.which = f->which + (size_t)p * IMAGE_WINDOW; r.k = f->k + (size_t)p * (IMAGE_WINDOW / 2); r.blocks = n; \
            image_fir_asm(&r); \
            x += n * step; p += n * parts; \
          } }
      #elif defined(IMAGE_LANES) && IMAGE_LANES == 16
      #define IMAGE_FIR(D, S, W, FROM, N, BIAS, SHIFT, LO, HI, X, K) { \
          const int32_t *at = f->at; const uint8_t *which = f->which; const int16_t *k = f->k; \
          const __mmask64 m = sizeof(S) == 1 ? 0x5555555555555555ull : ~0ull; \
          for (int x = 0; x < (W); x += 16, at += f->pairs, which += 64 * f->pairs, k += 32 * f->pairs) { \
            if (*at < 0) { const int e = x + 16 < (W) ? x + 16 : (W); for (int b = x; b < e; b++) { const int x = b; IMAGE_ONE(D, W, N, BIAS, SHIFT, LO, HI, X, K) } continue; } \
            __m512i v = _mm512_set1_epi32(BIAS); \
            for (int p = 0; p < ((N) + 1) / 2; p++) \
              v = _mm512_add_epi32(v, _mm512_madd_epi16(_mm512_maskz_permutexvar_epi8(m, _mm512_load_si512(which + 64 * p), \
                                                                                      _mm512_loadu_si512(s + at[p])), _mm512_load_si512(k + 32 * p))); \
            v = _mm512_min_epi32(_mm512_max_epi32(_mm512_srai_epi32(v, SHIFT), _mm512_set1_epi32(LO)), _mm512_set1_epi32(HI)); \
            if (sizeof(D) == 1) _mm_storeu_si128((__m128i *)(d + x), _mm512_cvtepi32_epi8(v)); \
            else if (sizeof(D) == 2) _mm256_storeu_si256((__m256i *)(d + x), _mm512_cvtepi32_epi16(v)); \
            else _mm512_storeu_si512(d + x, v); \
          } }
      #elif defined(IMAGE_LANES)
      #define IMAGE_FIR(D, S, W, FROM, N, BIAS, SHIFT, LO, HI, X, K) { \
          const int32_t *at = f->at; const uint8_t *which = f->which; const int16_t *k = f->k; \
          const int q = f->pairs; \
          for (int x = 0; x < (W); x += 8, at += 2 * q, which += 32 * q, k += 16 * q) { \
            if (*at < 0 || x + 8 > (W) || at[q] < 0) { \
              const int e = x + 8 < (W) ? x + 8 : (W); for (int b = x; b < e; b++) { const int x = b; IMAGE_ONE(D, W, N, BIAS, SHIFT, LO, HI, X, K) } continue; } \
            __m256i v = _mm256_set1_epi32(BIAS); \
            for (int p = 0; p < ((N) + 1) / 2; p++) { \
              const __m256i r = _mm256_loadu2_m128i((const __m128i *)(s + at[q + p]), (const __m128i *)(s + at[p])); \
              const __m256i i = _mm256_loadu2_m128i((const __m128i *)(which + 16 * (q + p)), (const __m128i *)(which + 16 * p)); \
              const __m256i c = _mm256_loadu2_m128i((const __m128i *)(k + 8 * (q + p)), (const __m128i *)(k + 8 * p)); \
              v = _mm256_add_epi32(v, _mm256_madd_epi16(_mm256_shuffle_epi8(r, i), c)); \
            } \
            v = _mm256_min_epi32(_mm256_max_epi32(_mm256_srai_epi32(v, SHIFT), _mm256_set1_epi32(LO)), _mm256_set1_epi32(HI)); \
            int32_t t[8]; \
            if (sizeof(D) == 4) _mm256_storeu_si256((__m256i *)(d + x), v); \
            else { _mm256_storeu_si256((__m256i *)t, v); for (int l = 0; l < 8; l++) d[x + l] = (D)t[l]; } \
          } }
      #else
      #define IMAGE_FIR(D, S, W, FROM, N, BIAS, SHIFT, LO, HI, X, K) { (void)f; for (int x = 0; x < (W); x++) IMAGE_ONE(D, W, N, BIAS, SHIFT, LO, HI, X, K) }
      #endif

      #if defined(IMAGE_FIR_ASM)
      // to[b] = the window at s + at[b], permuted by which[b], for the n blocks. n > 0
      static void image_pick_asm(void *to, const void *from, const int32_t *at, const uint8_t *which, long n, long scale) {
        __asm__ volatile(
      #if IMAGE_FIR_ASM != 512
          // xmm4: 16 in each byte, xmm3: 112 (0x70)
          "vpcmpeqb %%xmm3, %%xmm3, %%xmm3\n\t" "vpabsb %%xmm3, %%xmm4\n\t" "vpsllw $4, %%xmm4, %%xmm4\n\t"
          "vpsllw $3, %%xmm4, %%xmm3\n\t" "vpsubb %%xmm4, %%xmm3, %%xmm3\n\t"
      #endif
          "1:\n\t" "movslq (%2), %%rax\n\t" "imulq %5, %%rax\n\t"
      #if IMAGE_FIR_ASM == 512
          "vmovdqu64 (%1,%%rax), %%zmm0\n\t" "vmovdqa64 (%3), %%zmm1\n\t" "vpermt2b 64(%1,%%rax), %%zmm1, %%zmm0\n\t"
          "vmovdqu64 %%zmm0, (%0)\n\t" "addq $64, %0\n\t" "addq $64, %3\n\t"
      #else
          // the pick from the two windows: pshufb takes 0 for an index with its top bit, which index + 0x70 has from 16 on and
          // index - 16 has below 16
          "vmovdqa (%3), %%xmm1\n\t" "vpaddusb %%xmm3, %%xmm1, %%xmm2\n\t" "vpsubb %%xmm4, %%xmm1, %%xmm1\n\t"
          "vmovdqu (%1,%%rax), %%xmm0\n\t" "vpshufb %%xmm2, %%xmm0, %%xmm0\n\t"
          "vmovdqu 16(%1,%%rax), %%xmm2\n\t" "vpshufb %%xmm1, %%xmm2, %%xmm2\n\t" "vpor %%xmm2, %%xmm0, %%xmm0\n\t"
          "vmovdqu %%xmm0, (%0)\n\t" "addq $16, %0\n\t" "addq $16, %3\n\t"
      #endif
          "addq $4, %2\n\t" "decq %4\n\t" "jnz 1b\n\t" "vzeroupper"
          : "+r"(to), "+r"(from), "+r"(at), "+r"(which), "+r"(n) : "r"(scale) : "memory", "cc", "rax", "xmm0", "xmm1",
            // (vzeroupper clears the upper halves of all 16, which a gcc build with -D__EDG__ may have values in)
            "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7", "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15");
      }
      #define IMAGE_PICK(D, W, X) { \
          const int step = IMAGE_WINDOW / (int)sizeof(D); \
          for (int x = 0, b = 0; x < (W);) { \
            int n = 0; \
            while (x + (n + 1) * step <= (W) && f->at[b + n] >= 0) n++; \
            if (!n) { const int e = x + step < (W) ? x + step : (W); for (; x < e; x++) d[x] = s[(X)[x]]; b++; continue; } \
            image_pick_asm(d + x, s, f->at + b, f->which + (size_t)b * IMAGE_WINDOW, n, sizeof d[0]); \
            x += n * step; b += n; \
          } }
      #elif defined(IMAGE_LANES)
      #if IMAGE_LANES == 16
      #define IMAGE_MOVE(D, A, I) _mm512_storeu_si512(D, _mm512_permutex2var_epi8(_mm512_loadu_si512(A), _mm512_load_si512(I), _mm512_loadu_si512((const char *)(A) + 64)))
      #else
      static inline void image_move(void *to, const void *from, const uint8_t *which) {
        const __m128i i = _mm_load_si128((const __m128i *)which);
        const __m128i lo = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i *)from), _mm_adds_epu8(i, _mm_set1_epi8(0x70)));
        const __m128i hi = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i *)((const char *)from + 16)), _mm_sub_epi8(i, _mm_set1_epi8(16)));
        _mm_storeu_si128((__m128i *)to, _mm_or_si128(lo, hi));
      }
      #define IMAGE_MOVE(D, A, I) image_move(D, A, I)
      #endif
      #define IMAGE_PICK(D, W, X) { \
          const int n = IMAGE_WINDOW / (int)sizeof(D); \
          for (int x = 0, b = 0; x < (W); x += n, b++) { \
            if (f->at[b] >= 0) IMAGE_MOVE(d + x, s + f->at[b], f->which + (size_t)b * IMAGE_WINDOW); \
            else for (int e = x; e < x + n && e < (W); e++) d[e] = s[(X)[e]]; \
          } }
      #else
      #define IMAGE_PICK(D, W, X) { (void)f; for (int x = 0; x < (W); x++) d[x] = s[(X)[x]]; }
      #endif

    C

    API = <<~C
      typedef struct { int threads; C **c; void *temp[%<temps>d + 1]; } image_plan;

      void image_free(image_plan *p) {
        if (!p) return;
        for (int i = 0; p->c && i < p->threads; i++) free(p->c[i]);
        for (int i = 0; i < %<temps>d; i++) free(p->temp[i]);
        free(p->c);
        free(p);
      }

      static int allocate(image_plan *p) {
      %<allocate>s
        if (!(p->c = calloc(p->threads, sizeof *p->c))) return 0;
        for (int i = 0; i < p->threads; i++) {
          C *c = p->c[i] = aligned_alloc(64, (sizeof(C) + 63) / 64 * 64);
          if (!c) return 0;
      %<set>s
        }
        return 1;
      }

      // One plan is for one caller at a time. NULL: no memory
      image_plan *image_new(int threads) {
        image_plan *p = calloc(1, sizeof *p);
        if (!p) return 0;
        p->threads = threads > 0 ? threads : 1;
        if (allocate(p)) return p;
        image_free(p);
        return 0;
      }

      // The images in the order of the model's inputs and outputs, without gaps between the rows
      void image_run(image_plan *p, const uint8_t *const in[%<inputs>d], uint8_t *const out[%<outputs>d]) {
        #pragma omp parallel num_threads(p->threads)
        {
      #ifdef _OPENMP
          const int t = omp_get_thread_num(), n = omp_get_num_threads();
      #else
          const int t = 0, n = 1;
      #endif
          C *c = p->c[t];
          c->in = in; c->out = out;
      %<calls>s
        }
      }
    C

    # OnnxModel::Model -> C
    def render(model)
      r = Reader.new(model.graph)
      Emitter.new(r, Plan.new(r)).run
    rescue OnnxGraph::Error => e
      raise Error, e.message
    end
  end
end

if $PROGRAM_NAME == __FILE__
  begin
    $stdout.write(UopGen::HostImage.render(UopGen::OnnxModel.load(ARGV.fetch(0) { abort "usage: host_image.rb MODEL.onnx > out.c" })))
  rescue UopGen::HostImage::Error, UopGen::OnnxModel::Error => e
    abort "host_image: #{e.message}"
  end
end
