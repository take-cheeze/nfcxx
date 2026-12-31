# frozen_string_literal: true
# Colour filters: their operators on planes (scripts/vision_filters.py) and options (scripts/vision_ffmpeg_filters.py).
# A float32 of one operation on float32s is Vision.f32 of the double's result.
require_relative "options"

module UopGen
  module Vision
    module Ops
      module_function

      def f32(x) = Vision.f32(x)

      def spread(p) = [p[0].max(p[1]).max(p[2]), p[0].min(p[1]).min(p[2])]

      # How much a pixel is red, yellow, green, cyan, blue, magenta.
      def ranges(g, planes)
        r, gr, b = planes
        most = ->(x, y) { g.max(x, y) }
        least = ->(x, y) { g.min(x, y) }
        [g.sub(r, most.(gr, b)), g.sub(least.(r, gr), b), g.sub(gr, most.(r, b)), g.sub(least.(gr, b), r),
         g.sub(b, most.(r, gr)), g.sub(least.(r, b), gr)].map { |v| g.clamp(v) }
      end

      Nodes.written("hue", %w[sin cos]) do |g, planes, a|
        u, v = planes.map { |p| g.add(p, -128) }
        s = a["sin"]
        c = a["cos"]
        half = (1 << 15) + (128 << 16)
        [[[u, c], [v, -s]], [[u, s], [v, c]]].map { |t| g.clamp(g.shr(g.sum(t, half), 16)) }
      end

      Nodes.written("colormatrix", %w[coefficients]) do |g, planes, a|
        y, u, v = planes
        c = a["coefficients"]
        du = g.add(u, -128)
        dv = g.add(v, -128)
        small = g.sum([[du, c[0]], [dv, c[1]]], 1_081_344)
        if small.size != y.size
          [2, 3].each do |axis|
            n = y.size[axis - 2]
            shift = small.size[axis - 2] == n ? 0 : 1
            small = g.pick(small, axis, (0...n).map { |i| i >> shift })
          end
        end
        [g.clamp(g.shr(g.add(small, g.mul(g.add(y, -16), 65_536)), 16)),
         *[2, 4].map { |i| g.clamp(g.shr(g.sum([[du, c[i]], [dv, c[i + 1]]], 8_421_376), 16)) }]
      end

      Nodes.written("colorchannelmixer", %w[tables]) do |g, planes, a|
        t = a["tables"].each_slice(256).each_slice(3).to_a
        (0...3).map do |i|
          g.clamp(g.add(g.add(g.table(t[i][0], planes[0]), g.table(t[i][1], planes[1])), g.table(t[i][2], planes[2])))
        end
      end

      Nodes.written("colorbalance", %w[shadows midtones highlights]) do |g, planes, a|
        p = planes.map { |v| g.real(v) / 255 }
        hi, lo = Ops.spread(p)
        li = hi + lo
        b = Ops.f32(0.333)
        scale = Ops.f32(0.7)
        dark = (li.rsub(b) * 4 + 0.5).clip(0, 1) * scale
        mid = ((li - b) * 4 + 0.5).clip(0, 1) * ((li.rsub(1.0) - b) * 4 + 0.5).clip(0, 1) * scale
        light = ((li + b - 1) * 4 + 0.5).clip(0, 1) * scale
        p.zip(a["shadows"], a["midtones"], a["highlights"]).map do |v, s, m, h|
          ((v + dark * Ops.f32(s) + mid * Ops.f32(m) + light * Ops.f32(h)).clip(0, 1) * 255).nearest
        end
      end

      # The planes and the numbers are G B R.
      Nodes.written("vibrance", %w[intensity balance luma alternate]) do |g, planes, a|
        one = Ops.f32(1.0 / 255.0)
        p = planes.map { |v| g.real(v) * one }
        hi, lo = Ops.spread(p)
        spread = hi - lo
        k = a["luma"].map { |v| Ops.f32(v) }
        luma = p[0] * k[0] + p[2] * k[2] + p[1] * k[1]
        p.zip(a["balance"]).map do |v, x|
          x = Ops.f32(Ops.f32(a["intensity"]) * Ops.f32(x))
          sign = ((a["alternate"] != 0 ? 1 : -1) * (x > 0 ? 1 : -1)).to_f
          c = (spread * sign).rsub(1) * x + 1
          ((luma + (v - luma) * c) * 255).byte
        end
      end

      # G B R.
      Nodes.written("colorcontrast", %w[contrast weights preserve]) do |g, planes, a|
        gg, bb, rr = planes.map { |v| g.real(v) }
        half = Ops.f32(0.5)
        rc, gm, by = a["contrast"].map { |v| Ops.f32(Ops.f32(v) * half) }
        rcw, gmw, byw = a["weights"].map { |v| Ops.f32(v) }
        scale = Ops.f32(1.0 / Ops.f32(Ops.f32(gmw + byw) + rcw))
        gd = gg - (bb + rr) * 0.5
        bd = bb - (rr + gg) * 0.5
        rd = rr - (gg + bb) * 0.5
        x = gd * gm
        y = bd * by
        z = rd * rc
        n = [[gg + x, gg - y, gg - z], [bb - x, bb + y, bb - z], [rr - x, rr - y, rr + z]].map do |a0, a1, a2|
          ((a0 * gmw + a1 * byw + a2 * rcw) * scale).clip(0, 255)
        end
        hi, lo = Ops.spread([rr, gg, bb])
        top, low = Ops.spread([n[2], n[0], n[1]])
        lf = (hi + lo) / (top + low + 2.0**-23)
        preserve = Ops.f32(a["preserve"])
        n.map { |v| (v + (v * lf - v) * preserve).byte }
      end

      Nodes.written("colorcorrect", %w[low high saturation]) do |g, planes, a|
        y, u, v = planes
        one = Ops.f32(1.0 / 255.0)
        [2, 3].each do |axis|
          n = u.size[axis - 2]
          shift = n == y.size[axis - 2] ? 0 : 1
          y = g.pick(y, axis, (0...n).map { |i| i << shift })
        end
        y = g.real(y) * one
        out = [u, v].zip(a["low"], a["high"]).map do |p, lo, hi|
          lo = Ops.f32(lo)
          hi = Ops.f32(hi)
          (((g.real(p) * one - 0.5 + y * Ops.f32(hi - lo) + lo) * a["saturation"] + 0.5) * 255).byte
        end
        out
      end

      # R G B.
      Nodes.written("colortemperature", %w[color mix preserve]) do |g, planes, a|
        old = planes.map { |v| g.real(v) }
        new = old.zip(a["color"]).map { |v, c| v + (v * Ops.f32(c) - v) * a["mix"] }
        if a["preserve"] != 0
          new = new.map { |v| v.max(0.0) }
          eps = 2.0**-23
          h0, l0 = Ops.spread(old)
          h1, l1 = Ops.spread(new)
          k = (h0 + l0 + eps) / (h1 + l1 + eps)
          new = new.map { |v| v + (v * k - v) * a["preserve"] }
        end
        new.map(&:byte)
      end

      # R G B. colors: bits for red yellow green cyan blue magenta.
      Nodes.written("huesaturation", %w[matrix whole colors strength]) do |g, planes, a|
        m = a["matrix"].each_slice(3).to_a
        new = (0...3).map do |c|
          g.shr(g.sum(planes.each_with_index.map { |v, i| [v, m[i][c].to_i] }), 16)
        end
        next new.map { |v| g.clamp(v) } if a["whole"] != 0

        f = nil
        Ops.ranges(g, planes).each_with_index do |own, i|
          f = f.nil? ? own : g.max(f, own) if a["colors"][i] == 1
        end
        strength = Ops.f32(a["strength"])
        f = g.table((0..255).map { |i| [Ops.f32(i * strength), 255].min.to_i }, f)
        planes.zip(new).map do |v, n|
          g.clamp(g.add(v, g.shr(g.mul(g.add(g.mul(g.sub(n, v), f), 128), 257), 16)))
        end
      end

      # R G B. adjust: cyan, magenta, yellow, black for each of the six colours, whites, neutrals and blacks.
      Nodes.written("selectivecolor", %w[adjust relative]) do |g, planes, a|
        r, gr, b = planes
        hi = g.max(g.max(r, gr), b)
        lo = g.min(g.min(r, gr), b)
        grey = (0..255).map { |i| (2 * i - 255).abs }
        how = Ops.ranges(g, planes) + [
          g.table((0..255).map { |i| i > 128 ? 2 * i - 255 : 0 }, lo),
          g.shr(g.sub(g.sub(g.flat(r.h, r.w, 255), g.table(grey, hi)), g.add(g.table(grey, lo), -256)), 1),
          g.table((0..255).map { |i| [255 - 2 * i, 0].max }, hi)
        ]
        adjust = a["adjust"].map { |v| Ops.f32(v) }.each_slice(4).to_a
        how = how.zip(adjust).select { |_, row| row.any? { |v| v != 0 } }.map { |s, row| [g.real(g.clamp(s)), row] }
        planes.each_with_index.map do |v, i|
          x = g.real(v) * Ops.f32(1.0 / 255.0)
          more = nil
          how.each do |s, row|
            k = Ops.f32(Ops.f32(Ops.f32(-1.0 - row[i]) * row[3]) - row[i])
            k = if a["relative"] != 0
                  (x.rsub(1) * k).max(x * -1)
                else
                  (x * -1).max(k)
                end
            t = (k.min(x.rsub(1)) * s).round
            more = more.nil? ? t : g.add(more, t)
          end
          more.nil? ? v : g.clamp(g.add(v, more))
        end
      end

      Nodes.written("lut2", %w[table]) { |g, planes, a| [g.table(a["table"], g.add(g.mul(planes[1], 256), planes[0]))] }
    end

    module FFmpeg
      module Colour
        module_function

        LEVELS = [%w[i min], %w[i max], %w[o min], %w[o max]].flat_map { |io, m| "rgba".chars.map { |c| "#{c}#{io}#{m}" } }
        MIXER = "rgba".chars.product("rgba".chars).map(&:join)
        LUMA = { "bt709" => [0.7152, 0.0722, 0.2126], "fcc" => [0.59, 0.11, 0.3], "bt601" => [0.587, 0.114, 0.299],
                 "smpte240m" => [0.701, 0.087, 0.212], "bt2020" => [0.678, 0.0593, 0.2627] }.freeze
        HUES = { "r" => 1, "y" => 2, "g" => 4, "c" => 8, "b" => 16, "m" => 32, "a" => 63 }.freeze
        ADJUSTED = %w[reds yellows greens cyans blues magentas whites neutrals blacks].freeze
        PRESETS = {
          "none" => {}, "darker" => { "m" => "0/0 0.5/0.4 1/1" }, "lighter" => { "m" => "0/0 0.4/0.5 1/1" },
          "negative" => { "m" => "0/1 1/0" },
          "color_negative" => { "r" => "0.129/1 0.466/0.498 0.725/0", "g" => "0.109/1 0.301/0.498 0.517/0",
                                "b" => "0.098/1 0.235/0.498 0.423/0" },
          "cross_process" => { "r" => "0/0 0.25/0.156 0.501/0.501 0.686/0.745 1/1",
                               "g" => "0/0 0.25/0.188 0.38/0.501 0.745/0.815 1/0.815", "b" => "0/0 0.231/0.094 0.709/0.874 1/1" },
          "increase_contrast" => { "m" => "0/0 0.149/0.066 0.831/0.905 0.905/0.98 1/1" },
          "linear_contrast" => { "m" => "0/0 0.305/0.286 0.694/0.713 1/1" },
          "medium_contrast" => { "m" => "0/0 0.286/0.219 0.639/0.643 1/1" },
          "strong_contrast" => { "m" => "0/0 0.301/0.196 0.592/0.6 0.686/0.737 1/1" },
          "vintage" => { "r" => "0/0.11 0.42/0.51 1/0.95", "g" => "0/0 0.50/0.48 1/1", "b" => "0/0.22 0.49/0.44 1/0.8" }
        }.freeze

        def f32(x) = Vision.f32(x)

        def rgb(f) = "rgb".chars.map { |c| f.comps.index(c) }

        def gbr(f) = "gbr".chars.map { |c| f.comps.index(c) }

        def byte(v) = v.to_i.clamp(0, 255)

        def floats(o, keys, default, lo, hi) = keys.map { |k| f32(FFmpeg.float_option(o, k, default, lo, hi)) }

        def colorlevels(f, o)
          raise Error, "preserve is not supported" unless %w[none 0].include?(o.fetch("preserve", "none"))

          "rgb".chars.zip(rgb(f)).each do |c, p|
            v = [["imin", 0], ["imax", 1], ["omin", 0], ["omax", 1]].map do |k, d|
              (FFmpeg.float_option(o, "#{c}#{k}", d, k[0] == "i" ? -1 : 0, 1) * 255).round(half: :even)
            end
            raise Error, "levels that are measured from each frame" if v[0] < 0 || v[1] < 0
            raise Error, "#{c}: the input's black and white point are the same" if v[0] == v[1]

            k = f32((v[3] - v[2]).to_f / (v[1] - v[0]))
            FFmpeg.table_on((0..255).map { |x| f32(f32(f32(x - v[0]) * k) + v[2]).truncate.clamp(0, 255) }, f, p)
          end
          nil
        end

        def points(text)
          raise Error, "the points '#{text}'" unless /\A\s*[\d.]+\/[\d.]+(\s+[\d.]+\/[\d.]+)*\s*\z/.match?(text)

          pts = text.split.map do |p|
            p.split("/").map do |v|
              raise Error, "the points '#{text}'" unless /\A(\d+\.?\d*|\.\d+)\z/.match?(v)

              v.to_f
            end
          end
          bad = pts.any? { |p| p.any? { |v| v < 0 || v > 1 } } || pts.each_cons(2).any? { |a, b| (a[0] * 255).to_i >= (b[0] * 255).to_i }
          raise Error, "the points '#{text}' are outside of 0..1, or not one after the other" if bad

          pts
        end

        # The natural cubic spline.
        def spline(pts)
          n = pts.size
          x = pts.map { |p| p[0] }
          y = pts.map { |p| p[1] }
          return [byte(y[0] * 255)] * 256 if n == 1

          h = x.each_cons(2).map { |a, b| b - a }
          r = [0.0] * n
          m = Array.new(n) { [0.0, 1.0, 0.0] }
          (1...(n - 1)).each do |i|
            r[i] = 6 * ((y[i + 1] - y[i]) / h[i] - (y[i] - y[i - 1]) / h[i - 1])
            m[i] = [h[i - 1], 2 * (h[i - 1] + h[i]), h[i]]
          end
          (1...n).each do |i|
            den = m[i][1] - m[i][0] * m[i - 1][2]
            k = den != 0 ? 1.0 / den : 1.0
            m[i][2] *= k
            r[i] = (r[i] - m[i][0] * r[i - 1]) * k
          end
          (n - 2).downto(0) { |i| r[i] = r[i] - m[i][2] * r[i + 1] }
          out = [byte(y[0] * 255)] * 256
          (0...(n - 1)).each do |i|
            b = (y[i + 1] - y[i]) / h[i] - h[i] * r[i] / 2.0 - h[i] * (r[i + 1] - r[i]) / 6.0
            c = r[i] / 2.0
            d = (r[i + 1] - r[i]) / (6.0 * h[i])
            first = (x[i] * 255).to_i
            (first..(x[i + 1] * 255).to_i).each do |j|
              t = (j - first) * 1.0 / 255
              out[j] = byte((y[i] + b * t + c * t * t + d * t * t * t) * 255)
            end
          end
          ((x[-1] * 255).to_i..255).each { |j| out[j] = byte(y[-1] * 255) }
          out
        end

        def sign(v) = (v > 0 ? 1 : 0) - (v < 0 ? 1 : 0)

        def pchip(pts)
          n = pts.size
          x = pts.map { |p| p[0] * 255 }
          y = pts.map { |p| p[1] * 255 }
          return [byte(y[0])] * 256 if n == 1

          h = x.each_cons(2).map { |a, b| b - a }
          m = y.each_cons(2).zip(h).map { |(a, b), w| (b - a) / w }
          return (0..255).map { |i| byte(i * m[0] + (y[0] - x[0] * m[0])) } if n == 2

          end_ = lambda do |h0, h1, m0, m1|
            d = ((2 * h0 + h1) * m0 - h0 * m1) / (h0 + h1)
            next 0.0 if sign(d) != sign(m0)

            sign(m0) != sign(m1) && d.abs > 3.0 * m0.abs ? 3.0 * m0 : d
          end
          d = [end_.(h[0], h[1], m[0], m[1])]
          (0...(n - 2)).each do |i|
            if sign(m[i + 1]) != sign(m[i]) || m[i] == 0 || m[i + 1] == 0
              d << 0.0
            else
              a = 2 * h[i + 1] + h[i]
              b = h[i + 1] + 2 * h[i]
              d << (a + b) / (a / m[i] + b / m[i + 1])
            end
          end
          d << end_.(h[-1], h[-2], m[-1], m[-2])
          half = lambda do |t, v, s|
            t2 = t * t
            t3 = t2 * t
            v * (3.0 * t2 - 2.0 * t3) + s * (t3 - t2)
          end
          (0..255).map do |i|
            if i < x[0]
              byte(y[0])
            elsif i >= x[-1]
              byte(y[-1])
            else
              k = (0...(n - 1)).find { |j| i < x[j + 1] }
              t = (i - x[k]) / h[k]
              byte(half.(1 - t, y[k], -h[k] * d[k]) + half.(t, y[k + 1], h[k] * d[k + 1]))
            end
          end
        end

        def curves(f, o)
          raise Error, "psfile and plot are not supported" if o.key?("psfile") || o.key?("plot")

          preset = FFmpeg.choice(o, "preset", "none", PRESETS)
          curve = FFmpeg.choice(o, "interp", "natural", { "natural" => :spline, "pchip" => :pchip, "0" => :spline, "1" => :pchip })
          given = ->(v) { v && !v.empty? ? v : nil }
          text = { "m" => given.(o["master"]) || preset["m"] }
          [%w[r red], %w[g green], %w[b blue]].each { |c, n| text[c] = given.(o[n]) || given.(o["all"]) || preset[c] }
          t = text.transform_values { |v| v && !v.strip.empty? ? send(curve, points(v)) : (0..255).to_a }
          "rgb".chars.zip(rgb(f)).each do |c, p|
            FFmpeg.table_on(given.(text["m"]) ? t[c].map { |v| t["m"][v] } : t[c], f, p)
          end
          nil
        end

        def hue(f, o)
          never = %w[n pts r t tb]
          raise Error, "h and H" if o.key?("h") && o.key?("H")

          h = if o.key?("H")
                f32(FFmpeg.evaluate("hue", o["H"], {}, never))
              else
                f32(FFmpeg.evaluate("hue", o.fetch("h", "0"), {}, never) * Math::PI / 180)
              end
          s, b = [["s", "1"], ["b", "0"]].map { |k, d| f32([[f32(FFmpeg.evaluate("hue", o.fetch(k, d), {}, never)), -10].max, 10].min) }
          sin = FFmpeg.lrint(Math.sin(h) * 65_536 * s, "hue")
          cos = FFmpeg.lrint(Math.cos(h) * 65_536 * s, "hue")
          FFmpeg.table_on((0..255).map { |x| byte(x + b * 25.5) }, f, 0) if b != 0
          f.on([1, 2], "hue", sin: sin, cos: cos)
          nil
        end

        def colormatrix(f, o)
          raise Error, "an odd number of rows: ffmpeg writes a row behind the image" if f.fmt == "yuv420p" && f.h.odd?

          names = LUMA.keys.to_h { |n| [n, n] }.merge(%w[bt470 bt470bg smpte170m].to_h { |n| [n, "bt601"] })
          raise Error, "src is not given, and not known of the frames" if !o.key?("src") && !LUMA.key?(f.matrix)

          src = FFmpeg.choice(o, "src", f.matrix, names)
          dst = FFmpeg.choice(o, "dst", nil, names)
          raise Error, "src and dst are the same" if src == dst && o.key?("src")

          matrix = lambda do |key|
            k = LUMA[key]
            b = 0.5 / (k[1] - 1)
            r = 0.5 / (k[2] - 1)
            [k.dup, [b * k[0], 0.5, b * k[2]], [r * k[0], r * k[1], 0.5]]
          end
          inverse = lambda do |mm|
            (a, b, c), (d, e, g), (h, i, j) = mm
            det = 1 / (a * (e * j - g * i) - b * (d * j - g * h) + c * (d * i - e * h))
            [[det * (e * j - g * i), det * (c * i - b * j), det * (b * g - c * e)],
             [det * (g * h - d * j), det * (a * j - c * h), det * (c * d - a * g)],
             [det * (d * i - e * h), det * (b * h - a * i), det * (a * e - b * d)]]
          end
          rgbm = inverse.(matrix.(src))
          yuv = matrix.(dst)
          m = yuv.map { |y| (0...3).map { |j| y[0] * rgbm[0][j] + y[1] * rgbm[1][j] + y[2] * rgbm[2][j] } }
          n = m.map { |row| row.map { |v| v < 0 ? (v * 65_536 - 0.5 + 2.0**-52).to_i : (v * 65_536 + 0.5).to_i } }
          f.on([0, 1, 2], "colormatrix", coefficients: [n[0][1], n[0][2], n[1][1], n[1][2], n[2][1], n[2][2]])
          f.matrix = dst
          nil
        end

        def colorchannelmixer(f, o)
          if !%w[none 0].include?(o.fetch("pc", "none")) || FFmpeg.float_option(o, "pa", 0, 0, 1) != 0
            raise Error, "pc is not supported"
          end

          gain = MIXER.to_h { |k| [k, FFmpeg.float_option(o, k, k[0] == k[1] ? 1 : 0, -2, 2)] }
          tables = "rgb".chars.flat_map do |a|
            "rgb".chars.flat_map { |b| (0..255).map { |i| (i * gain[a + b]).round(half: :even) } }
          end
          f.on(rgb(f), "colorchannelmixer", tables: tables)
          nil
        end

        def colorbalance(f, o)
          raise Error, "pl is not supported" if Text.switch(o.fetch("pl", "0"))

          values = %w[shadows midtones highlights].to_h do |n|
            [n.to_sym, floats(o, "rgb".chars.map { |c| c + n[0] }, 0, -1, 1)]
          end
          f.on(rgb(f), "colorbalance", **values)
          nil
        end

        def vibrance(f, o)
          luma = [["glum", 0.715158], ["blum", 0.212656], ["rlum", 0.072186]].map { |k, d| f32(FFmpeg.float_option(o, k, d, 0, 1)) }
          f.on(gbr(f), "vibrance", intensity: floats(o, ["intensity"], 0, -2, 2)[0],
                                   balance: floats(o, %w[gbal bbal rbal], 1, -10, 10), luma: luma,
                                   alternate: Text.switch(o.fetch("alternate", "0")) ? 1 : 0)
          nil
        end

        def colorcontrast(f, o)
          contrast = floats(o, %w[rc gm by], 0, -1, 1)
          weights = floats(o, %w[rcw gmw byw], 0, 0, 1)
          if f32(f32(weights[1] + weights[2]) + weights[0]) > 2.0**-23
            f.on(gbr(f), "colorcontrast", contrast: contrast, weights: weights, preserve: floats(o, ["pl"], 0, 0, 1)[0])
          end
          nil
        end

        def colorcorrect(f, o)
          raise Error, "analyze measures each frame" unless %w[manual 0].include?(o.fetch("analyze", "manual"))

          f.on([0, 1, 2], "colorcorrect", out: [1, 2], low: floats(o, %w[bl rl], 0, -1, 1), high: floats(o, %w[bh rh], 0, -1, 1),
                                          saturation: floats(o, ["saturation"], 1, -3, 3)[0])
          nil
        end

        def colortemperature(f, o)
          unit = ->(v) { [[f32(v), 0.0].max, 1.0].min }
          k, mix, keep = [["temperature", 6500, 1000, 40_000], ["mix", 1, 0, 1], ["pl", 0, 0, 1]].map do |n, d, lo, hi|
            f32(FFmpeg.float_option(o, n, d, lo, hi))
          end
          k = f32(k / f32(100))
          if k <= 66
            r = 1.0
            g = unit.(f32(f32(f32(0.39008157876901960784) * f32(Math.log(k))) - f32(0.63184144378862745098)))
          else
            t = f32(k - f32(60))
            r, g = [[1.29293618606274509804, -0.1332047592], [1.12989086089529411765, -0.0755148492]].map do |a, b|
              unit.(f32(f32(a) * f32(t**f32(b))))
            end
          end
          b = if k >= 66
                1.0
              elsif k <= 19
                0.0
              else
                unit.(f32(f32(f32(0.54320678911019607843) * f32(Math.log(f32(k - f32(10))))) - f32(1.19625408914)))
              end
          f.on(rgb(f), "colortemperature", color: [r, g, b], mix: mix, preserve: keep)
          nil
        end

        def colorize(f, o)
          h, s, l, mix = [["hue", 0, 360], ["saturation", 0.5, 1], ["lightness", 0.5, 1], ["mix", 1, 1]].map do |n, d, hi|
            f32(FFmpeg.float_option(o, n, d, 0, hi))
          end
          h = f32(h / f32(360))
          third = f32(1.0 / 3.0)
          sixth = f32(1.0 / 6.0)
          if s == 0
            r = g = b = l
          else
            q = l < 0.5 ? f32(l * f32(1.0 + s)) : f32(f32(l + s) - f32(l * s))
            p = f32(f32(2.0 * l) - q)
            part = lambda do |t|
              t = f32(t + 1) if t < 0
              t = f32(t - 1) if t > 1
              next f32(p + f32(f32(f32(q - p) * 6.0) * t)) if t < sixth
              next q if t < 0.5

              two = f32(2.0 / 3.0)
              t < two ? f32(p + f32(f32(f32(q - p) * f32(two - t)) * 6.0)) : p
            end
            r = part.(f32(h + third))
            g = part.(h)
            b = part.(f32(h - third))
          end
          y = ((0.2126 * 219.0 / 255.0 * r + 0.7152 * 219.0 / 255.0 * g + 0.0722 * 219.0 / 255.0 * b) * 255).to_i
          u = ((-(0.11457 * 224.0 / 255.0) * r - 0.38543 * 224.0 / 255.0 * g + 0.5 * 224.0 / 255.0 * b + 0.5) * 255).to_i
          v = ((0.5 * 224.0 / 255.0 * r - 0.45415 * 224.0 / 255.0 * g - 0.04585 * 224.0 / 255.0 * b + 0.5) * 255).to_i
          fy = f32(y)
          FFmpeg.table_on((0..255).map { |x| f32(fy + f32(f32(x - fy) * mix)).truncate }, f, 0)
          [[1, u], [2, v]].each { |pl, c| FFmpeg.table_on([c] * 256, f, pl) }
          nil
        end

        def flags(text, names)
          text.split("+", -1).reduce(0) do |n, part|
            raise Error, "the flags #{text}" unless names.key?(part) || /\A\d+\z/.match?(part)

            n | (names.key?(part) ? names[part] : part.to_i)
          end
        end

        # b then a, in the order of ffmpeg's sums, in float32.
        def times(a, b)
          (0...3).map do |y|
            (0...3).map { |x| f32(f32(f32(b[y][0] * a[0][x]) + f32(b[y][1] * a[1][x])) + f32(b[y][2] * a[2][x])) }
          end
        end

        def eye = Array.new(3) { |y| Array.new(3) { |x| x == y ? 1.0 : 0.0 } }

        def turn(axis, sin, cos)
          j, k = { "x" => [1, 2], "y" => [2, 0], "z" => [0, 1] }[axis]
          t = eye
          t[j][j] = cos
          t[k][k] = cos
          t[j][k] = sin
          t[k][j] = -sin
          t
        end

        def shear(x, y)
          t = eye
          t[0][2] = x
          t[1][2] = y
          t
        end

        def huesaturation(f, o)
          hue = f32(FFmpeg.float_option(o, "hue", 0, -180, 180))
          s, i = %w[saturation intensity].map { |k| f32(1.0 + f32(FFmpeg.float_option(o, k, 0, -1, 1))) }
          colors = flags(o.fetch("colors", "a"), HUES) & 63
          strength = f32(FFmpeg.float_option(o, "strength", 1, 0, 100))
          weights = [["rw", 0.333], ["gw", 0.334], ["bw", 0.333]].map { |k, d| f32(FFmpeg.float_option(o, k, d, 0, 1)) }
          m = Array.new(3) { |y| Array.new(3) { |x| x == y ? i : 0.0 } }
          rest = f32(1.0 - s)
          m = times(Array.new(3) { |y| Array.new(3) { |x| f32(f32(rest * weights[y]) + (x == y ? s : 0.0)) } }, m)
          root2 = f32(Math.sqrt(2))
          root3 = f32(Math.sqrt(3))
          xs = f32(1.0 / root2)
          ys = f32(-1.0 / root3)
          yc = f32(Math.sqrt(2) / root3)
          m = times(turn("y", ys, yc), times(turn("x", xs, xs), m))
          angle = f32(hue * Math::PI / 180)
          zs = f32(Math.sin(angle))
          zc = f32(Math.cos(angle))
          if Text.switch(o.fetch("lightness", "0"))
            r, g, b = weights
            r = g unless f.like[2] # in 6.1.1 red counts as much as green
            x, y, z = (0...3).map { |j| f32(f32(f32(f32(r * m[0][j]) + f32(g * m[1][j])) + f32(b * m[2][j])) + 0.0) }
            sx = f32(x / z)
            sy = f32(y / z)
            m = times(shear(sx, sy), m)
            m = times(shear(-sx, -sy), times(turn("z", zs, zc), m))
          else
            m = times(turn("z", zs, zc), m)
          end
          m = times(turn("x", -xs, xs), times(turn("y", -ys, yc), m))
          whole = strength >= 99 && colors == 63
          if colors != 0
            matrix = m.flatten.map { |v| FFmpeg.lrint(f32(v * 65_536.0), "the matrix") }
            f.on(rgb(f), "huesaturation", matrix: matrix, whole: whole ? 1 : 0, colors: colors, strength: strength)
          end
          nil
        end

        def selectivecolor(f, o)
          raise Error, "psfile is not supported" if o.key?("psfile")

          adjust = ADJUSTED.flat_map do |k|
            v = o.fetch(k, "").split.map { |t| f32(Text.number(t)) }
            raise Error, "#{k}=#{o[k]}" if v.size > 4 || v.any? { |t| t.abs > 1 }

            v + [0.0] * (4 - v.size)
          end
          how = FFmpeg.choice(o, "correction_method", "absolute", { "absolute" => 0, "0" => 0, "relative" => 1, "1" => 1 })
          f.on(rgb(f), "selectivecolor", adjust: adjust, relative: how) if adjust.any? { |v| v != 0 }
          nil
        end

        # The colour of chromakey and chromahold as U and V, of the full range.
        def chroma_key(rgb_, o)
          return rgb_[1, 2] if Text.switch(o.fetch("yuv", "0"))

          [[-0.16874, -0.33126, 0.5], [0.5, -0.41869, -0.08131]].map do |ks|
            ((ks.zip(rgb_).sum { |k, c| (k * 1024).round(half: :even) * c } + 511) >> 10) + 128
          end
        end

        def chromahold(f, o)
          raise Error, "an odd size" if f.w % (1 << f.sub[1][0]) != 0 || f.h % (1 << f.sub[1][1]) != 0

          rgb_ = Text.colour(o.fetch("color", "black"))
          cu, cv = chroma_key(rgb_, o)
          near, blend = [["similarity", 0.01, 0.00001], ["blend", 0, 0]].map { |k, d, lo| f32(FFmpeg.float_option(o, k, d, lo, 1)) }
          k = Array.new(65_536) do |at|
            u = at & 255
            v = at >> 8
            diff = Math.sqrt(((u - cu)**2 + (v - cv)**2) / (255.0 * 255.0 * 2.0))
            next diff <= near ? 1.0 : 0.0 unless blend > 0.0001

            1.0 - ((diff - near) / blend).clamp(0.0, 1.0)
          end
          old = f.fork
          [1, 2].each do |p|
            g = old.fork
            table = Array.new(65_536) { |at| (128 + ((p == 1 ? at & 255 : at >> 8) - 128) * k[at]).to_i }
            g.on([1, 2], "lut2", out: [p], table: table)
            f.flush
            f.names[p] = g.names[p]
          end
          nil
        end
      end

      filter("colorlevels", RGBS, [*Colour::LEVELS, "preserve"], &one { |f, o| Colour.colorlevels(f, o) })
      filter("curves", RGBS, %w[preset master/m red/r green/g blue/b all psfile plot interp], &one { |f, o| Colour.curves(f, o) })
      filter("hue", P4, %w[h s H b], &one { |f, o| Colour.hue(f, o) })
      filter("colormatrix", %w[yuv420p yuv422p yuv444p], %w[src dst], &one { |f, o| Colour.colormatrix(f, o) })
      filter("colorchannelmixer", RGBS, [*Colour::MIXER, "pc", "pa"], &one { |f, o| Colour.colorchannelmixer(f, o) })
      filter("colorbalance", RGBS, %w[s m h].flat_map { |k| %w[r g b].map { |c| c + k } } + ["pl"],
             &one { |f, o| Colour.colorbalance(f, o) })
      filter("vibrance", RGBS, %w[intensity rbal gbal bbal rlum glum blum alternate], &one { |f, o| Colour.vibrance(f, o) })
      filter("colorcontrast", RGBS, %w[rc gm by rcw gmw byw pl], &one { |f, o| Colour.colorcontrast(f, o) })
      filter("colorcorrect", P4, %w[rl bl rh bh saturation analyze], &one { |f, o| Colour.colorcorrect(f, o) })
      filter("colortemperature", RGBS, %w[temperature mix pl], &one { |f, o| Colour.colortemperature(f, o) })
      filter("colorize", P4, %w[hue saturation lightness mix], &one { |f, o| Colour.colorize(f, o) })
      filter("huesaturation", %w[rgb24 bgr24], %w[hue saturation intensity colors strength rw gw bw lightness],
             &one { |f, o| Colour.huesaturation(f, o) })
      filter("selectivecolor", %w[rgb24 bgr24], ["correction_method", *Colour::ADJUSTED, "psfile"],
             &one { |f, o| Colour.selectivecolor(f, o) })
      filter("chromahold", %w[yuv420p yuv422p yuv444p], %w[color similarity blend yuv], &one { |f, o| Colour.chromahold(f, o) })
    end
  end
end
