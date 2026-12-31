# frozen_string_literal: true
# OpenCV's cvtColor, resize and inRange on 8-bit planes, in exact integers: scripts/vision_resize.py in Ruby.
module UopGen
  module Vision
    module Resize
      FORWARD = { "YCrCb" => [["r", 11682], ["b", 9241]], "YUV" => [["b", 8061], ["r", 14369]] }.freeze
      # (u, v) -> b, g, r, as shifts of 14 bits. u is the difference of blue, v that of red
      BACK = { "YCrCb" => [29049, -5636, -11698, 22987], "YUV" => [33292, -6472, -9519, 18678] }.freeze

      module_function

      def round_shift(g, v, s) = g.shr(g.add(v, 1 << (s - 1)), s)

      def gray(g, b, gr, r) = g.shr(g.sum([[b, 3735], [gr, 19235], [r, 9798]], 1 << 14), 15)

      def forward(space)
        lambda do |g, b, gr, r|
          y = g.shr(g.sum([[b, 1868], [gr, 9617], [r, 4899]], 1 << 13), 14)
          of = { "b" => b, "r" => r }
          [y, *FORWARD[space].map { |c, k| g.clamp(g.shr(g.add(g.mul(g.sub(of[c], y), k), (128 << 14) + (1 << 13)), 14)) }]
        end
      end

      def back(space)
        kb, gu, gv, kr = BACK[space]
        lambda do |g, y, a, b|
          u, v = space == "YCrCb" ? [b, a] : [a, b]
          blue = round_shift(g, g.sum([[u, kb]], -128 * kb), 14)
          green = round_shift(g, g.sum([[u, gu], [v, gv]], -128 * (gu + gv)), 14)
          red = round_shift(g, g.sum([[v, kr]], -128 * kr), 14)
          [blue, green, red].map { |d| g.clamp(g.add(y, d)) }
        end
      end

      def hsv(hrange)
        lambda do |g, b, gr, r|
          sdiv = [0] + (1...256).map { |i| ((255 << 12).to_f / i).round(half: :even) }
          hdiv = [0] + (1...256).map { |i| ((hrange << 12) / (6.0 * i)).round(half: :even) }
          v = g.max(b, g.max(gr, r))
          diff = g.clamp(g.sub(v, g.min(b, g.min(gr, r)))) # never negative, but a table asks for the proof
          s = g.clamp(round_shift(g, g.mul(diff, g.table(sdiv, v)), 12))
          two = g.mul(diff, 2)
          four = g.mul(diff, 4)
          h = g.where("Equal", v, r, g.sub(gr, b), g.where("Equal", v, gr, g.add(g.sub(b, r), two), g.add(g.sub(r, gr), four)))
          h = round_shift(g, g.mul(h, g.table(hdiv, diff)), 12)
          [g.clamp(g.add(h, g.where("Greater", h, -1, 0, hrange))), s, v]
        end
      end

      def swap(f) = ->(g, r, gr, b) { f.call(g, b, gr, r) }
      def reversed(f) = ->(g, *a) { f.call(g, *a).reverse }

      GRAY = ->(g, b, gr, r) { [Resize.gray(g, b, gr, r)] }
      COLOURS = {
        "BGR2GRAY" => GRAY, "RGB2GRAY" => swap(GRAY), "GRAY2BGR" => ->(_g, y) { [y, y, y] },
        "BGR2RGB" => ->(_g, b, gr, r) { [r, gr, b] }, "BGR2HSV" => hsv(180), "RGB2HSV" => swap(hsv(180)),
        "BGR2HSV_FULL" => hsv(256), "RGB2HSV_FULL" => swap(hsv(256))
      }.merge(%w[YCrCb YUV].flat_map do |s|
        [["BGR2#{s}", forward(s)], ["RGB2#{s}", swap(forward(s))], ["#{s}2BGR", back(s)], ["#{s}2RGB", reversed(back(s))]]
      end.to_h).freeze

      def cvt_color(g, planes, a)
        code = a["code"]
        unless COLOURS.key?(code)
          raise Error, "the colour conversion #{code} is not supported (there are #{COLOURS.keys.join(', ')})"
        end
        raise Error, "#{code} of #{planes.size} channels" unless planes.size == (code.start_with?("GRAY") ? 1 : 3)

        COLOURS[code].call(g, *planes)
      end

      def in_range(g, planes, a)
        lo, hi = a["lowerb"], a["upperb"]
        raise Error, "inRange has a bound for each channel" unless lo.size == hi.size && hi.size == planes.size

        out = nil
        planes.zip(lo, hi) do |v, low, high|
          one = g.table((0...256).map { |i| low <= i && i <= high ? 255 : 0 }, v)
          out = out.nil? ? one : g.min(out, one)
        end
        [out]
      end

      # --- resize. For each row or column of the result: the ones of the source that it reads, and their weights

      def nearest(s, d)
        scale = 1.0 / (d.to_f / s)
        (0...d).map { |i| [i * scale, s - 1].min.to_i }
      end

      def nearest_exact(s, d)
        scale = s.to_f / d
        f = scale * 0.5
        (0...d).map do
          v = [f.floor, s - 1].min
          f += scale
          v
        end
      end

      def f32(x) = Vision.f32(x)

      # Weights of 11 bits. Beyond the edge the columns drop the fraction, and the rows read the same row twice.
      def linear(s, d, kind, rows)
        inv = d.to_f / s
        scale = 1.0 / inv
        at = []
        weights = []
        d.times do |i|
          if kind == "INTER_AREA" # that enlarges
            x = (i * scale).floor
            f = f32((i + 1) - (x + 1) * inv)
            f = f <= 0 ? 0.0 : f32(f - f.floor)
          else
            f = f32((i + 0.5) * scale - 0.5)
            x = f.floor
            f = f32(f - f32(x))
          end
          x, f = [[x, 0].max, s - 1].min, 0.0 if !rows && (x < 0 || x >= s - 1)
          at << [x, x + 1].map { |v| [[v, 0].max, s - 1].min }
          weights << [f32(1.0 - f), f].map { |v| f32(v * 2048.0).round(half: :even) }
        end
        [at, weights]
      end

      def linear_exact(s, d)
        scale = 1.0 / (d.to_f / s)
        at = []
        weights = []
        d.times do |i|
          f = scale * (i + 0.5) - 0.5
          x = f.floor
          if x < 0 || s == 1 || x >= s - 1
            x = [[x, 0].max, s - 1].min
            w = 0
          else
            w = ((f - x) * 256).round(half: :even)
          end
          at << [x, [x + 1, s - 1].min]
          weights << [256 - w, w]
        end
        [at, weights]
      end

      # The mean of fy * fx pixels. It is computed as float(sum) * float(1 / n), and halves go to the even neighbour, but for
      # 2 x 2.
      def area(g, v, fy, fx)
        n = fy * fx
        raise Error, "resize: INTER_AREA of #{fy} x #{fx} pixels" if n > 1 << 14

        [[2, fy], [3, fx]].each do |axis, f|
          next unless f > 1

          parts = (0...f).map { |j| g.pick(v, axis, (j...v.size[axis - 2]).step(f).to_a) }
          v = g.sum(parts.map { |p| [p, 1] })
        end
        two = fy == 2 && fx == 2
        if two || n.odd?
          out = g.div(g.add(v, n.div(2)), n)
          got = ->(s) { (s + n.div(2)).div(n) }
        else
          quotient = g.div(v, n)
          odd = g.sub(quotient, g.mul(g.div(quotient, 2), 2))
          odd.lo, odd.hi = 0, 1
          out = g.div(g.add(g.add(v, n.div(2) - 1), odd), n)
          got = ->(s) { (s + n.div(2) - 1 + s.div(n) % 2).div(n) }
        end
        unless two
          r = f32(1.0 / n)
          exact = (0..255 * n).all? { |s| f32(s.to_f * r).round(half: :even) == got.(s) }
          raise Error, "resize: INTER_AREA of #{fy} x #{fx} pixels is not exact" unless exact
        end
        g.clamp(out)
      end

      INTERPOLATIONS = %w[INTER_NEAREST INTER_LINEAR INTER_AREA INTER_LINEAR_EXACT INTER_NEAREST_EXACT].freeze

      def resize(g, planes, a)
        h, w, kind = a["height"], a["width"], a["interpolation"]
        raise Error, "resize to #{w}x#{h}" if h < 1 || w < 1
        unless INTERPOLATIONS.include?(kind)
          raise Error, "resize: #{kind} is not supported: OpenCV computes it in floating point, and not alike on every machine"
        end
        raise "resize of #{planes.size} planes" unless planes.size == 1

        v = planes[0]
        return [v] if v.size == [h, w]

        if kind.start_with?("INTER_NEAREST")
          at = kind == "INTER_NEAREST" ? method(:nearest) : method(:nearest_exact)
          return [g.pick(g.pick(v, 2, at.call(v.h, h)), 3, at.call(v.w, w))]
        end
        whole = v.h % h == 0 && v.w % w == 0
        return [area(g, v, 2, 2)] if [v.h, v.w] == [2 * h, 2 * w] # all of them are the mean of 2 x 2 pixels then

        if kind == "INTER_AREA" && v.h >= h && v.w >= w
          raise Error, "resize: INTER_AREA from #{v.w}x#{v.h} to #{w}x#{h}, which are no whole factors" unless whole

          return [area(g, v, v.h.div(h), v.w.div(w))]
        end
        if kind == "INTER_LINEAR_EXACT"
          x = g.fir(v, 3, *linear_exact(v.w, w))
          return [g.shr(g.fir(x, 2, *linear_exact(v.h, h), 1 << 15), 16)]
        end
        x = g.shr(g.fir(v, 3, *linear(v.w, w, kind, false)), 4)
        [g.shr(g.fir(x, 2, *linear(v.h, h, kind, true), 2, 16), 2)]
      end

      Nodes.written("CvtColor", ["code"], domain: CV) { |g, planes, a| cvt_color(g, planes, a) }
      Nodes.written("InRange", %w[lowerb upperb], domain: CV) { |g, planes, a| in_range(g, planes, a) }
      Nodes.written("Resize", %w[width height interpolation], domain: CV) { |g, planes, a| resize(g, planes, a) }
    end
  end
end
