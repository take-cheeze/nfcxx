# frozen_string_literal: true
# colorspace and chromakey: the rest of scripts/vision_filters_warp.py and vision_ffmpeg_warp.py but haldclut, in Ruby.
require_relative "warp"

module UopGen
  module Vision
    module Colorspace
      T = Text
      F = FFmpeg

      module_function

      def f64_255 = 255.0 * 255.0 * 2

      # --- operators

      def chromakey(g, planes, a)
        u, v = planes[0], planes[1]
        ku, kv = a["color"]
        near, blend = a["key"].map { |k| Float(k) }
        sw, sh = a["sub"]
        h, w = a["size"]
        du, dv = g.add(u, -ku), g.add(v, -kv)
        square = ->(d) { g.make(d, 0, [d.lo**2, d.hi**2].max, "Mul", d, d) }
        x2 = square.(du)
        total2 = g.add(x2, square.(dv))
        off = (g.real(total2, :float64) / f64_255).sqrt

        ys, xs = (0...h).to_a, (0...w).to_a
        part = ->(y, x) { g.pick(g.pick(off, 2, y.map { |n| n >> sh }), 3, x.map { |n| n >> sw }) }
        rows = ->(of, yes, no) { g.real_where("Equal", g.rows(of.map { |b| b ? 1 : 0 }, w), 1, yes, no) }
        total, zero = nil, nil
        [-1, 0, 1].each do |i|
          [-1, 0, 1].each do |j|
            y, x = ys.map { |n| (n + i).clamp(0, h - 1) }, xs.map { |n| (n + j).clamp(0, w - 1) }
            t = part.(y, x)
            if i == 1 # below the last row
              below = part.(y, [j < 0 ? w - 2 : w - 1] * w)
              t = rows.(ys.map { |n| n == h - 1 }, below, t)
            end
            if j < 0 # left of the first column: what the last pixel of the row before had
              before = part.(ys.map { |n| (n + i - 1).clamp(0, h - 1) }, [w - 2] * w)
              if i == 1
                other = part.([h - 1] * h, [w - 2] * w)
                before = rows.(ys.map { |n| n == h - 1 }, other, before)
              end
              none = ys.map { |n| n == 0 || n + i - 1 < 0 }
              zero = before * 0.0 if zero.nil?
              before = rows.(none, zero, before)
              t = g.real_where("Equal", g.cols(xs.map { |n| n == 0 ? 1 : 0 }, h), 1, before, t)
            end
            if i < 0 # above the first row nothing was ever read
              zero = t * 0.0 if zero.nil?
              t = rows.(ys.map { |n| n == 0 }, zero, t)
            end
            total = total.nil? ? t : total + t
          end
        end
        diff = total / 9.0
        return [(((diff - near) / blend).clip(0, 1) * 255.0).int] if blend > 0.0001

        [g.above(diff, near, 255, 0)]
      end

      def to_luma(g, v, like)
        g.pick(g.pick(v, 2, (0...like.h).map { |i| v.h < like.h ? i >> 1 : i }), 3, (0...like.w).map { |i| v.w < like.w ? i >> 1 : i })
      end

      def colorspace_yuv(g, planes, a)
        m = a["matrix"].each_slice(3).to_a
        off, to = a["zero"]
        y = planes[0]
        u, v = planes.drop(1).map { |p| g.add(p, -128) }
        m.zip([true, false, false]).map do |k, luma|
          s = g.sum([[u, k[1]], [v, k[2]]], 1 << 13)
          if luma
            own = g.mul(g.add(y, -off), k[0])
            s = g.add(own, k[1] != 0 || k[2] != 0 ? to_luma(g, s, y) : 1 << 13)
          end
          g.clamp(g.add(g.shr(s, 14), luma ? to : 128))
        end
      end

      def colorspace(g, planes, a)
        times = lambda do |name, v, shift, lo, hi, plus = 0|
          a[name].each_slice(3).map { |k| g.clamp(g.add(g.shr(g.sum(v.zip(k), 1 << (shift - 1)), shift), plus), lo, hi) }
        end
        off, to = a["zero"]
        sw, sh = a["sub"]
        y = g.add(planes[0], -off)
        u, v = planes.drop(1).map { |p| to_luma(g, g.add(p, -128), y) }
        rgb = times.("to_rgb", [y, u, v], 7, -32_768, 32_767)
        table = ->(name) { rgb.map { |c| g.table(a[name], g.clamp(g.add(c, 2048), 0, 32_767)) } }
        unless a["linear"].empty?
          rgb = table.("linear")
          rgb = times.("mix", rgb, 14, -32_768, 32_767) unless a["mix"].empty?
          rgb = table.("back")
        end
        luma = times.("to_yuv", rgb, 21, 0, 255, to)[0]
        if sw != 0
          rgb = rgb.map do |c|
            four = (0...(1 << sh)).flat_map do |i|
              [0, 1].map { |j| g.pick(g.pick(c, 2, i.step(c.h - 1, 1 << sh).to_a), 3, j.step(c.w - 1, 2).to_a) }
            end
            g.shr(g.add(four.drop(1).reduce(four[0]) { |p, q| g.add(p, q) }, 1 << sh), 1 + sh)
          end
        end
        [luma, *times.("to_yuv", rgb, 21, 0, 255, 128).drop(1)]
      end

      Nodes.written("colorspace_yuv", %w[matrix zero]) { |g, planes, a| Colorspace.colorspace_yuv(g, planes, a) }
      Nodes.written("colorspace", %w[to_rgb linear mix back to_yuv zero sub]) { |g, planes, a| Colorspace.colorspace(g, planes, a) }
      Nodes.written("chromakey", %w[color key sub size]) { |g, planes, a| Colorspace.chromakey(g, planes, a) }

      # --- chromakey

      def chroma_key(rgb, o)
        return rgb[1..2] if T.switch(o.fetch("yuv", "0"))

        [[-0.16874, -0.33126, 0.5], [0.5, -0.41869, -0.08131]].map do |ks|
          (ks.zip(rgb).map { |k, c| (k * 1024).round(half: :even) * c }.sum + 511 >> 10) + 128
        end
      end

      def key_filter(f, o)
        rgb = T.colour(o.fetch("color", "black"))
        near, blend = F::Warp.floats(o, ["similarity"], 0.01, 0.00001, 1) + F::Warp.floats(o, ["blend"], 0, 0, 1)
        f.on([1, 2], "chromakey", out: [3], color: chroma_key(rgb, o), key: [F::Warp.repr(near), F::Warp.repr(blend)],
                                  sub: f.sub[1].to_a, size: [f.h, f.w])
        nil
      end

      # --- colorspace

      D65, C, DCI = [0.3127, 0.3290], [0.3100, 0.3160], [0.3140, 0.3510]
      FILM = [D65, [0.630, 0.340], [0.295, 0.605], [0.155, 0.077]].freeze
      PRIMARIES = {
        "bt709" => [D65, [0.640, 0.330], [0.300, 0.600], [0.150, 0.060]], "bt470m" => [C, [0.670, 0.330], [0.210, 0.710], [0.140, 0.080]],
        "bt470bg" => [D65, [0.640, 0.330], [0.290, 0.600], [0.150, 0.060]],
        "smpte170m" => [D65, [0.630, 0.340], [0.310, 0.595], [0.155, 0.070]],
        "smpte240m" => [D65, [0.630, 0.340], [0.310, 0.595], [0.155, 0.070]],
        "smpte428" => [nil, [0.735, 0.265], [0.274, 0.718], [0.167, 0.009]],
        "smpte431" => [DCI, [0.680, 0.320], [0.265, 0.690], [0.150, 0.060]],
        "smpte432" => [D65, [0.680, 0.320], [0.265, 0.690], [0.150, 0.060]],
        "film" => [C, [0.681, 0.319], [0.243, 0.692], [0.145, 0.049]], "bt2020" => [D65, [0.708, 0.292], [0.170, 0.797], [0.131, 0.046]],
        "jedec-p22" => FILM, "ebu3213" => FILM
      }.freeze
      BT709, G22, G28 = [1.099, 0.018, 0.45, 4.5], [1.0, 0.0, 1 / 2.2, 0.0], [1.0, 0.0, 1 / 2.8, 0.0]
      SRGB = [1.055, 0.0031308, 1 / 2.4, 12.92].freeze
      TRC = { "bt709" => BT709, "smpte170m" => BT709, "iec61966-2-4" => BT709, "xvycc" => BT709, "bt2020-10" => BT709, "bt470m" => G22,
              "gamma22" => G22, "bt470bg" => G28, "gamma28" => G28, "smpte240m" => [1.1115, 0.0228, 0.45, 4.0],
              "linear" => [1.0, 0.0, 1.0, 0.0], "srgb" => SRGB, "iec61966-2-1" => SRGB, "bt2020-12" => [1.0993, 0.0181, 0.45, 4.5] }.freeze
      LUMA = { "fcc" => [0.30, 0.59, 0.11], "bt470bg" => [0.299, 0.587, 0.114], "smpte170m" => [0.299, 0.587, 0.114],
               "bt709" => [0.2126, 0.7152, 0.0722], "smpte240m" => [0.212, 0.701, 0.087], "bt2020nc" => [0.2627, 0.6780, 0.0593],
               "bt2020ncl" => [0.2627, 0.6780, 0.0593] }.freeze
      ALL = { "bt470m" => %w[smpte170m bt470m gamma22], "bt470bg" => %w[bt470bg bt470bg gamma28],
              "bt601-6-525" => %w[smpte170m smpte170m smpte170m], "bt601-6-625" => %w[bt470bg bt470bg smpte170m],
              "bt709" => %w[bt709 bt709 bt709], "smpte170m" => %w[smpte170m smpte170m smpte170m],
              "smpte240m" => %w[smpte240m smpte240m smpte240m], "bt2020" => %w[bt2020nc bt2020 bt2020-10] }.freeze
      ADAPT = { "bradford" => [[0.8951, 0.2664, -0.1614], [-0.7502, 1.7135, 0.0367], [0.0389, -0.0685, 1.0296]],
                "vonkries" => [[0.40024, 0.70760, -0.08081], [-0.22630, 1.16532, 0.04570], [0.0, 0.0, 0.91822]] }.freeze
      SPACE = { "bt709" => "bt709", "fcc" => "fcc", "bt470bg" => "bt601", "smpte170m" => "bt601", "smpte240m" => "smpte240m",
                "bt2020nc" => "bt2020", "bt2020ncl" => "bt2020" }.freeze

      def q(d) = (d * 100_000 + 0.5).to_i / 100_000.0

      def inverse(m)
        (a, b, c), (d, e, f), (g, h, i) = m
        out = [[e * i - h * f, -(b * i - h * c), b * f - e * c], [-(d * i - g * f), a * i - g * c, -(a * f - d * c)],
               [d * h - g * e, -(a * h - g * b), a * e - d * b]]
        det = 1.0 / (a * out[0][0] + d * out[0][1] + g * out[0][2])
        out.map { |row| row.map { |v| v * det } }
      end

      # ff_matrix_mul_3x3: b times a.
      def times3(a, b) = (0..2).map { |m| (0..2).map { |n| b[m][0] * a[0][n] + b[m][1] * a[1][n] + b[m][2] * a[2][n] } }

      def white(p) = p[0].nil? ? [1.0 / 3, 1.0 / 3] : p[0].map { |v| q(v) }

      def to_xyz(p)
        rgb = p.drop(1).map { |c| c.map { |v| q(v) } }
        xw, yw = white(p)
        m = [rgb.map { |x, y| x / y }, [1.0] * 3, rgb.map { |x, y| (1.0 - x - y) / y }]
        zw = 1.0 - xw - yw
        s = inverse(m).map { |r| r[0] * xw + r[1] * yw + r[2] * zw }
        m.map { |row| row.zip(s).map { |v, k| v * k } }
      end

      def adapt_matrix(ma, src, dst)
        cone = lambda do |w|
          w = [*w, 1.0 - w[0] - w[1]]
          ma.map { |r| r[0] * w[0] + r[1] * w[1] + r[2] * w[2] }
        end
        s, d = cone.(src), cone.(dst)
        times3(times3(ma, (0..2).map { |i| (0..2).map { |j| i == j ? d[i] / s[i] : 0.0 } }), inverse(ma))
      end

      def yuv_of(name)
        cr, cg, cb = LUMA[name].map { |v| q(v) }
        b, r = 0.5 / (cb - 1.0), 0.5 / (cr - 1.0)
        [[cr, cg, cb], [b * cr, b * cg, 0.5], [0.5, r * cg, r * cb]]
      end

      def gamma_tables(of, to)
        pow = WarpOps.method(:libm_pow)
        alpha, beta, gamma, delta = of
        a2, b2, g2, d2 = to
        back, linear = [], []
        32_768.times do |n|
          v = (n - 2048.0) / 28_672.0
          d = v <= -b2 ? -a2 * pow.(-v, g2) + (a2 - 1.0) : (v < b2 ? d2 * v : a2 * pow.(v, g2) - (a2 - 1.0))
          k = if v <= -beta * delta
                -pow.((1.0 - alpha - v) * (1.0 / alpha), 1.0 / gamma)
              else
                v < beta * delta ? v * (1.0 / delta) : pow.((v + alpha - 1.0) * (1.0 / alpha), 1.0 / gamma)
              end
          [[back, d], [linear, k]].each do |t, x| # NaN: the lower 32 bits of the least int64 are 0
            t << (x.nan? ? 0 : (x * 28_672.0).round(half: :even).clamp(-32_768, 32_767))
          end
        end
        [linear, back]
      end

      def whole_round(v) = v.round(half: :even)

      def colorspace_filter(f, o)
        side = lambda do |i|
          many = F.choice(o, "#{i}all", "unspecified", { "unspecified" => [nil] * 3 }.merge(ALL))
          got = %w[space primaries trc].zip(many).map { |k, d| o.fetch(i + k, d) }
          %w[space primaries trc].zip(got, [LUMA, PRIMARIES, TRC]) do |k, v, known|
            raise Error, v ? "colorspace: #{i}#{k}=#{v}" : "colorspace: say #{i}all, or #{i}#{k}" unless known.key?(v)
          end
          got
        end
        space, prim, trc = side.("i")
        space2, prim2, trc2 = side.("")
        ranges = { "tv" => 0, "mpeg" => 0, "pc" => 1, "jpeg" => 1 }
        full = F.choice(o, "irange", nil, ranges.merge(nil => f.full ? 1 : 0))
        full2 = F.choice(o, "range", nil, ranges.merge(nil => f.full ? 1 : 0))
        fmt = o.fetch("format", f.fmt)
        raise Error, "colorspace: format=#{fmt}" unless %w[yuv420p yuv422p yuv444p].include?(fmt)
        raise Error, "colorspace: dither=fsb hands an error from pixel to pixel" unless %w[none 0].include?(o.fetch("dither", "none"))
        if f.w % 2 != 0 || f.h % 2 != 0
          raise Error, "colorspace: #{f.w}x#{f.h}, whose last pixels ffmpeg makes with what is behind them in the memory"
        end
        adapt = F.choice(o, "wpadapt", "bradford", { "bradford" => "bradford", "vonkries" => "vonkries", "identity" => nil })
        fast = T.switch(o.fetch("fast", "0"))
        a, b, c, d = PRIMARIES[prim], PRIMARIES[prim2], TRC[trc], TRC[trc2]
        plain = fast || (a == b && c == d)
        to_rgb, to_yuv = inverse(yuv_of(space)), yuv_of(space2)
        steps, steps2 = [full, full2].map { |v| v != 0 ? [255, 255, 255] : [219, 224, 224] }
        zero = [full, full2].map { |v| v != 0 ? 0 : 16 }
        planes = [0, 1, 2]
        if plain && fmt == f.fmt
          if full != full2 || LUMA[space] != LUMA[space2]
            m = times3(to_rgb, to_yuv)
            matrix = (0..2).flat_map { |i| (0..2).map { |j| whole_round(16_384 * m[i][j] * steps2[i] * 256 / (steps[j] * 256)) } }
            f.on(planes, "colorspace_yuv", matrix: matrix, zero: zero)
          end
        else
          mix, linear, back = [], [], []
          unless plain
            linear, back = gamma_tables(c, d)
            if a != b
              here, there = to_xyz(a), inverse(to_xyz(b))
              here = times3(here, adapt_matrix(ADAPT[adapt], white(a), white(b))) if adapt && white(a) != white(b)
              mix = times3(here, there).flat_map { |row| row.map { |v| whole_round(16_384.0 * v) } }
            end
          end
          sub = F::FORMATS[fmt][0]
          to_rgb_q = to_rgb.flat_map { |row| row.each_with_index.map { |v, j| whole_round(28_672 * 128 * v / steps[j]) } }
          to_yuv_q = to_yuv.each_with_index.flat_map { |row, i| row.map { |v| whole_round((1 << 21) * steps2[i] * v / 28_672) } }
          f.on(planes, "colorspace", to_rgb: to_rgb_q, linear: linear, mix: mix, back: back, to_yuv: to_yuv_q, zero: zero, sub: sub[1].to_a)
          f.be(fmt, f.w, f.h)
        end
        f.full = full2 != 0 if o.key?("range") || !f.full.nil?
        f.matrix = SPACE[space2]
        nil
      end
    end

    module WarpOps
      def self.libm_pow(x, y)
        @pow ||= begin
          @libm_d ||= Fiddle.dlopen("libm.so.6")
          Fiddle::Function.new(@libm_d["pow"], [Fiddle::TYPE_DOUBLE, Fiddle::TYPE_DOUBLE], Fiddle::TYPE_DOUBLE)
        end
        @pow.call(x, y)
      end
    end

    module FFmpeg
      filter("chromakey", YUVA, %w[color similarity blend yuv], &one { |f, o| Colorspace.key_filter(f, o) })
      filter("colorspace", %w[yuv420p yuv422p yuv444p],
             %w[all space range primaries trc format fast dither wpadapt iall ispace irange iprimaries itrc],
             &one { |f, o| Colorspace.colorspace_filter(f, o) })
    end
  end
end
