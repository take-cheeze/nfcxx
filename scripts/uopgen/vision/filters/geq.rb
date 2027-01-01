# frozen_string_literal: true
# ffmpeg's `geq`: its expressions as nodes of the model.
#
# What the expression makes of the place alone is worked out here (a number for each pixel: an Array of rows, of one row or one
# column where it does not depend on the other), and what it makes of one pixel, for each of the 256 values; only the rest is
# arithmetic in the model.
require "fiddle"
require_relative "options"
require_relative "warp"

module UopGen
  module Vision
    module Geq
      INF = Float::INFINITY

      module_function

      # A function of the C library on doubles, so that the values are C's to the last bit.
      def libm(name, n = 1)
        (@libm_of ||= {})[name] ||= begin
          @libm ||= Fiddle.dlopen("libm.so.6")
          Fiddle::Function.new(@libm[name], [Fiddle::TYPE_DOUBLE] * n, Fiddle::TYPE_DOUBLE)
        end
      end

      def zero_signed(r, x) = r == 0 && (x < 0 || (x == 0 && (1 / x) < 0)) ? -0.0 : r

      def floor(x) = x.finite? ? zero_signed(x.floor.to_f, x) : x
      def ceil(x) = x.finite? ? zero_signed(x.ceil.to_f, x) : x
      def trunc(x) = x.finite? ? zero_signed(x.truncate.to_f, x) : x

      def round(a)
        return a unless a.finite?

        n = a.abs.floor.to_f
        v = n + (a.abs - n >= 0.5 ? 1.0 : 0.0)
        (a < 0 || (a == 0 && 1 / a < 0)) ? -v : v
      end

      def bool(v) = v ? 1.0 : 0.0

      def int64(x) = x.finite? && x.abs < 2.0**63 ? x.truncate : -(2**63)

      def div(a, b) = b != 0 ? a / b : a * INF

      def exp(x) = libm("exp").call(x)

      # On numbers that are known
      KNOWN = {
        "add" => ->(a, b) { a + b }, "mul" => ->(a, b) { a * b }, "neg" => ->(a) { -a }, "div" => ->(a, b) { div(a, b) },
        "abs" => ->(a) { a.abs }, "sqrt" => ->(a) { a < 0 ? Float::NAN : Math.sqrt(a) }, "floor" => ->(a) { floor(a) },
        "ceil" => ->(a) { ceil(a) }, "trunc" => ->(a) { trunc(a) }, "round" => ->(a) { round(a) },
        "mod" => ->(a, b) { a - floor(div(a, b)) * b }, "min" => ->(a, b) { a < b ? a : b }, "max" => ->(a, b) { a > b ? a : b },
        "eq" => ->(a, b) { bool(a == b) }, "gt" => ->(a, b) { bool(a > b) }, "gte" => ->(a, b) { bool(a >= b) },
        "lt" => ->(a, b) { bool(a < b) }, "lte" => ->(a, b) { bool(a <= b) }, "not" => ->(a) { bool(a == 0) },
        "between" => ->(a, lo, hi) { bool(a >= lo && a <= hi) },
        "clip" => ->(a, lo, hi) { (a < lo ? lo : (a > hi ? hi : a)) + (lo > hi ? Float::NAN : 0.0) },
        "if" => ->(c, a, b) { c != 0 ? a : b }, "ifnot" => ->(c, a, b) { c != 0 ? b : a },
        "sgn" => ->(a) { a.nan? ? a : ((a > 0 ? 1 : 0) - (a < 0 ? 1 : 0)).to_f }, "lerp" => ->(a, b, t) { a + (b - a) * t },
        "squish" => ->(a) { 1 / (1 + exp(4 * a)) }, "gauss" => ->(a) { exp(-a * a / 2) / Math.sqrt(2 * Math::PI) },
        "bitand" => ->(a, b) { (int64(a) & int64(b)).to_f }, "bitor" => ->(a, b) { (int64(a) | int64(b)).to_f }
      }.merge(%w[sin cos tan exp log atan asin acos sinh cosh tanh].to_h { |n| [n, ->(a) { libm(n).call(a) }] })
        .merge(%w[pow hypot atan2].to_h { |n| [n, ->(a, b) { libm(n, 2).call(a, b) }] }).freeze

      # The arrays, each of 1 or H rows and 1 or W columns, to one of all their rows and columns.
      def broadcast(f, arrays)
        h, w = arrays.map(&:size).max, arrays.map { |a| a[0].size }.max
        (0...h).map do |r|
          rows = arrays.map { |a| a[a.size == 1 ? 0 : r] }
          (0...w).map { |c| f.call(*rows.map { |row| row[row.size == 1 ? 0 : c] }) }
        end
      end

      def spread(a, h, w) = (0...h).map { |r| (0...w).map { |c| row = a[a.size == 1 ? 0 : r]; row[row.size == 1 ? 0 : c] } }

      def size(a) = a.size * a[0].size

      # A number for each pixel that is known. args: what it was made of, by op.
      class Place
        attr_reader :array, :op, :args

        def initialize(array, op = nil, args = [])
          @array, @op, @args = array, op, args
        end
      end

      # A number for each value of one pixel, an image.
      Byte = Struct.new(:image, :table)

      class Run
        def initialize(g, planes, a)
          @g, @planes, @nearest, @whole_frame = g, planes, a["nearest"] != 0, a["last"] != 0
          @h, @w = planes[a["plane"]].size
          names = a["rgb"] != 0 ? %w[g b r alpha] : %w[lum cb cr alpha]
          funcs = names.each_with_index.to_h { |n, i| [n, reader(i)] }
          funcs["p"] = reader(a["plane"])
          @reals = {}.compare_by_identity
          env = { "X" => [(0...@w).map(&:to_f)], "Y" => (0...@h).map { |y| [y.to_f] }, "W" => [[@w.to_f]], "H" => [[@h.to_f]],
                  "SW" => [[Float(a["scale"][0])]], "SH" => [[Float(a["scale"][1])]] }.transform_values { |v| Place.new(v) }
          expr = Text::Expression.new(a["expr"], env.keys, funcs: funcs, takes: 2, work: method(:work), signs: a["signs"] != 0)
          @value = made(expr.value(env))
        end

        def made(v) = v.is_a?(Float) || v.is_a?(Integer) ? Place.new([[v.to_f]]) : v

        def work(op, *args)
          args = args.map { |v| made(v) }
          if args.all?(Place)
            got = Geq.broadcast(KNOWN[op], args.map(&:array))
            return Place.new(got, op, [got.size, got[0].size].min > 1 ? args : [])
          end
          pixels = args.grep(Byte).map { |v| v.image.u8 }.uniq
          if pixels.size == 1 && args.all? { |v| v.is_a?(Byte) || (v.is_a?(Place) && Geq.size(v.array) == 1) }
            got = Geq.broadcast(KNOWN[op], args.map { |v| v.is_a?(Byte) ? [v.table] : [v.array[0]] })[0]
            got *= 256 if got.size == 1
            return Byte.new(args.grep(Byte)[0].image, got)
          end
          name = "on_#{op}"
          raise Error, "geq: #{op}(...) of more than one pixel, or of a pixel and its place" unless respond_to?(name, true)

          if %w[if ifnot].include?(op) && args[0].is_a?(Place) && Geq.size(args[0].array) == 1
            return args[(args[0].array[0][0] != 0) == (op == "if") ? 1 : 2]
          end
          send(name, *args.map { |v| real(v) })
        end

        # The value as a Real, or as a number if it is one everywhere.
        def real(v)
          return v unless v.is_a?(Place) || v.is_a?(Byte)

          @reals[v] = make_real(v) unless @reals.key?(v)
          @reals[v]
        end

        def make_real(v)
          g = @g
          known = v.is_a?(Place) ? v.array : [v.table]
          raise Error, "geq: a division by 0, or another value that is not a number" unless known.all? { |r| r.all?(&:finite?) }
          return g.real_table(v.table, v.image, :float64) if v.is_a?(Byte)
          return known[0][0].to_f if Geq.size(known) == 1
          return g.real_rows(known.map { |r| r[0] }, @w) if known[0].size == 1
          return g.real_cols(known[0], @h) if known.size == 1

          flat = known.flatten
          if flat.all? { |x| x == x.floor } && flat.max - flat.min < 256
            return g.real(g.plane(known.map { |r| r.map(&:to_i) }), :float64)
          end
          if v.op && v.op != "mod" && respond_to?("on_#{v.op}", true)
            args = v.args.map { |x| real(x) }
            unless args.all?(Float)
              begin
                return send("on_#{v.op}", *args)
              rescue ZeroDivisionError, FloatDomainError, RangeLeft
                # as below
              end
            end
          end
          g.real_plane(known, :float64) # doubles, as the values that are known are
        end

        # The value, a whole number that is not negative, as an image.
        def whole(v)
          g = @g
          return g.plane(Geq.spread(v.array, @h, @w).map { |r| r.map(&:to_i) }) if v.is_a?(Place)

          v.is_a?(Byte) ? g.table(v.table.map(&:to_i), v.image) : v.int
        end

        # --- on Reals and numbers

        def real?(x) = x.is_a?(Real)
        def any_real?(*v) = v.any? { |x| real?(x) }
        def const(v, like) = real?(v) ? v : like * 0.0 + v

        def on_add(a, b) = a + b
        def on_mul(a, b) = a * b
        def on_neg(a) = a * -1.0
        def on_div(a, b) = real?(a) ? a / b : const(a, b) / b
        def on_abs(a) = a.max(a * -1.0)

        def on_sqrt(a)
          raise Error, "geq: the root of what may be negative" if a.lo < 0

          a.sqrt
        end

        def on_floor(a) = a.floor
        def on_ceil(a) = (a * -1.0).floor * -1.0
        def on_trunc(a) = a.lo >= 0 ? a.floor : @g.real_above(a, 0, a.floor, on_ceil(a))

        def on_round(a)
          n = on_abs(a)
          f = n.floor
          rest = n - f
          zero = 0.0 * f
          n = f + @g.real_above(0.5, rest, zero, 1.0)
          return n if a.lo >= 0

          minus = n * -1.0
          @g.real_above(a, 0, n, minus)
        end

        def on_mod(a, b)
          first = const(a, b)
          first - on_div(a, b).floor * b
        end

        def on_min(a, b) = real?(a) ? a.min(b) : b.min(a)
        def on_max(a, b) = real?(a) ? a.max(b) : b.max(a)

        # yes if a > b, a number.
        def bit(a, b, yes = 1, no = 0) = @g.real(@g.above(a, b, yes, no), :float64)

        def on_gt(a, b) = bit(a, b)
        def on_lt(a, b) = bit(b, a)
        def on_gte(a, b) = bit(b, a, 0, 1)
        def on_lte(a, b) = bit(a, b, 0, 1)

        def on_eq(a, b)
          x = on_gte(a, b)
          x * on_lte(a, b)
        end

        def on_not(a) = on_eq(a, 0.0)

        def on_sgn(a)
          x = on_gt(a, 0.0)
          x - on_lt(a, 0.0)
        end

        def on_between(a, lo, hi)
          x = any_real?(a, lo) ? on_gte(a, lo) : Geq.bool(a >= lo)
          y = any_real?(a, hi) ? on_lte(a, hi) : Geq.bool(a <= hi)
          x * y
        end

        def on_clip(a, lo, hi)
          low, high = [lo, hi].map { |v| real?(v) ? [v.lo, v.hi] : [v, v] }
          raise Error, "geq: clip between a least value that may be above the most" if low[1] > high[0]

          a = any_real?(a, lo) ? on_max(a, lo) : [a, lo].max
          on_min(a, hi)
        end

        def on_lerp(a, b, t)
          d = any_real?(b) || !any_real?(a) ? b - a : const(b, a) - a
          d * t + a
        end

        def on_if(c, a, b)
          c = on_abs(c)
          return @g.real_above(c, 0, 0.0 * c + a, b) unless any_real?(a, b)

          @g.real_above(c, 0, a, b)
        end

        def on_ifnot(c, a, b) = on_if(c, b, a)

        # --- the frame

        def reader(plane) = ->(_env, x, y) { pixel(plane, made(x), made(y)) }

        def pixel(plane, x, y)
          return Place.new([[0.0]]) if plane >= @planes.size

          v = @planes[plane]
          places = [[x, v.w], [y, v.h]].map do |p, n|
            n -= @nearest || @whole_frame ? 1 : 2 # 6.1.1 never takes the last column and row alone
            raise Error, "geq: a plane of #{v.w}x#{v.h}" if n < 0
            if !real?(p) && (p.is_a?(Place) ? p.array.flatten : p.table).any?(&:nan?)
              raise Error, "geq: a place that is not a number"
            end

            p = work("clip", p, 0.0, n.to_f)
            at = work("trunc", p)
            part = @nearest ? Place.new([[0.0]]) : work("add", p, work("neg", at))
            if part.is_a?(Place) || part.is_a?(Byte)
              part = nil if (part.is_a?(Place) ? part.array.flatten : part.table).all? { |q| q == 0 }
            end
            [at, part]
          end
          (x, dx), (y, dy) = places

          behind = lambda do |p, n|
            p = work("add", p, 1.0)
            @whole_frame ? work("min", p, n - 1.0) : p
          end
          read = lambda do |i, j|
            yy = i != 0 ? behind.(y, v.h) : y
            xx = j != 0 ? behind.(x, v.w) : x
            fetch(v, yy, xx)
          end
          between = lambda do |d, a, b|
            near = work("mul", work("add", 1.0, work("neg", d)), a)
            work("add", near, work("mul", d, b))
          end
          return read.(0, 0) if @nearest || (!dx && !dy)

          zero = Place.new([[0.0]])
          lines = [0, 1].map { |i| between.(dx || zero, read.(i, 0), read.(i, 1)) }
          between.(dy || zero, *lines)
        end

        def fetch(v, y, x)
          g = @g
          if x.is_a?(Place) && y.is_a?(Place)
            xs, ys = x.array.map { |r| r.map(&:to_i) }, y.array.map { |r| r.map(&:to_i) }
            if xs.size == 1 && ys[0].size == 1
              rows = ys.map { |r| r[0] }
              rows *= @h if rows.size == 1
              cols = xs[0]
              cols *= @w if cols.size == 1
              got = g.pick(g.pick(v, 2, rows), 3, cols)
            else
              index = Geq.broadcast(->(a, b) { a * v.w + b }, [ys, xs])
              got = g.taken(v, g.plane(Geq.spread(index, @h, @w)))
            end
          else
            rows = whole(y)
            got = g.at(v, rows, whole(x))
          end
          Byte.new(got, (0...256).map(&:to_f))
        end

        # (uint8_t) of a double, as a processor of the x86 family does it: the lower bits of 32, and of any other number 0.
        def byte
          g, v = @g, @value
          known = ->(a) { a.finite? && a.truncate.abs < 2**31 ? a.truncate & 255 : 0 }
          return g.plane(Geq.spread(v.array, @h, @w).map { |r| r.map { |a| known.(a) } }) if v.is_a?(Place)
          return g.table(v.table.map { |a| known.(a) }, v.image) if v.is_a?(Byte)
          raise Error, "geq: a value that may be too large for an int" if [-v.lo, v.hi].max >= 2**31

          v = v.int
          0 <= v.lo && v.hi <= 255 ? v : g.clamp(g.sub(v, g.mul(g.shr(v, 8), 256)))
        end
      end

      Nodes.written("geq", %w[expr plane rgb nearest scale last signs]) do |g, planes, a|
        v = Run.new(g, planes, a).byte
        [g.add(v, 0)]
      rescue ZeroDivisionError => e
        raise Error, "geq: #{e.message}"
      end

      def self.filter_(f, o)
        rgb = !o.key?("lum_expr")
        names = { "red_expr" => "r", "green_expr" => "g", "blue_expr" => "b", "alpha_expr" => "a" }
        o = o.to_h { |k, v| [names.fetch(k) { k.delete_suffix("_expr") }, v] }
        if (rgb && (%w[r g b] & o.keys).empty?) || (!rgb && !(%w[r g b] & o.keys).empty?) || (rgb && !(%w[cb cr] & o.keys).empty?)
          raise Error, "geq: an expression for the luma, or for a colour of RGB"
        end
        raise Error, "geq would convert #{f.fmt}" if rgb != f.comps.include?("r")
        raise Error, "geq: a colour not given is read from the nullsrc" if rgb && f.junk && !(%w[r g b] - o.keys).empty?

        text = if rgb
                 "gbr".chars.map { |c| o.fetch(c, "#{c}(X,Y)") }
               else
                 [o["lum"], o.fetch("cb", o.fetch("cr", o["lum"])), o.fetch("cr", o.fetch("cb", o["lum"]))]
               end
        text << o.fetch("a", "0") # meant to be 255, but the depth is not known yet when ffmpeg 6.1 writes it
        how = o.fetch("interpolation", "bilinear")
        nearest = %w[nearest n 0].include?(how) ? 1 : 0
        raise Error, "geq: the interpolation" unless %w[nearest n 0 bilinear b 1].include?(how)

        f.flush
        inputs = f.names.dup
        outs = f.names.dup
        f.sub.size.times do |p|
          next if rgb && p < 3 && text[p] == "#{'gbr'[p]}(X,Y)" && nearest == 1

          h, w = f.size(p)
          outs[p] = f.name!
          f.node!("geq", inputs, [outs[p]], expr: text[p], plane: p, rgb: rgb ? 1 : 0, nearest: nearest, last: f.like[4] ? 1 : 0,
                                            signs: f.like[5] ? 1 : 0, scale: [FFmpeg::Warp.repr(w.fdiv(f.w)), FFmpeg::Warp.repr(h.fdiv(f.h))])
        end
        f.names = outs
        nil
      end
    end

    module FFmpeg
      filter("geq", Warp::GBR, %w[lum_expr/lum cb_expr/cb cr_expr/cr alpha_expr/a red_expr/r green_expr/g blue_expr/b interpolation/i],
             &one { |f, o| Geq.filter_(f, o) })
    end
  end
end
