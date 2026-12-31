# frozen_string_literal: true
# The options of the filters of warp_ops.rb: scripts/vision_ffmpeg_warp.py in Ruby (not geq, chromakey, haldclut, colorspace).
require "digest/md5"
require_relative "warp_ops"

module UopGen
  module Vision
    module FFmpeg
      module Warp
        T = Text
        PI = 3_294_199
        ONE = 1 << 20
        GBR = ["gray", *P4, "gbrp", "gbrap", *YUVA].freeze
        EDGES = %w[blank smear wrap mirror].freeze
        THREE = %w[eof_action shortest repeatlast].freeze
        FLAGS = { "u" => 1, "t" => 2, "a" => 8, "p" => 16 }.freeze

        module_function

        def f32(x) = Vision.f32(x)

        # repr() of Python's float
        def repr(x)
          return (x.nan? ? "nan" : x.positive? ? "inf" : "-inf") unless x.finite?

          x.to_f.to_s.sub(/\.0e/, "e")
        end

        def bool(o, key, default) = T.switch(o.fetch(key, default)) ? 1 : 0

        def floats(o, keys, default, lo, hi) = keys.map { |k| f32(FFmpeg.float_option(o, k, default, lo, hi)) }

        # What drawutils makes of a colour, for each plane.
        def fill(f, rgba)
          r, g, b = rgba[0, 3].map { |v| v / 255.0 }
          return f.comps.chars.map { |c| "rgba".chars.zip(rgba).to_h[c] } if f.comps.include?("r")

          kr, kg, kb = 0.299, 0.587, 0.114
          y = kr * r + kg * g + kb * b
          yuv = [y * 219 / 255 + 16.0 / 255, (b - y) / (2 * (1 - kb)) * 224 / 255 + 128.0 / 255,
                 (r - y) / (2 * (1 - kr)) * 224 / 255 + 128.0 / 255]
          [*yuv.map { |v| (v * 255 + 0.5).to_i }, rgba[3]].first(f.sub.size)
        end

        def background(f, text)
          raise Error, "the pixels outside: with 'none' they are what was in the memory" if text == "none"

          fill(f, T.colour(text))
        end

        # The planes of each size: [[[h, w], [plane, ...]]]
        def sizes(f) = (0...f.sub.size).group_by { |p| f.size(p) }.to_a

        def cdiv(a, b) = a >= 0 ? a.div(b) : -(-a).div(b)

        # int_sin: of an angle * 2^20, * 2^16.
        def sine(a)
          a = PI - a if a < 0
          a = a.remainder(2 * PI)
          a -= 2 * PI if a >= (PI * 3).div(2)
          a = PI - a if a >= PI.div(2)
          a2 = cdiv(a * a, ONE)
          res = 0
          (2..10).step(2) do |i|
            res += a
            a = cdiv(-a * a2, ONE * i * (i + 1))
          end
          (res + 8) >> 4
        end

        def rotate(f, o)
          turned = lambda do |size|
            ->(_env, a) { size.(*[Math.sin(a), Math.cos(a)].map { |v| f32(v) }).sum { |v| [0, v].max }.to_f }
          end
          chroma = f.sub.size > 2 ? f.sub[1] : [0, 0]
          env = %w[out_w ow out_h oh].to_h { |k| [k, Float::NAN] }
          env.merge!("in_w" => f.w.to_f, "iw" => f.w.to_f, "in_h" => f.h.to_f, "ih" => f.h.to_f,
                     "hsub" => (1 << chroma[0]).to_f, "vsub" => (1 << chroma[1]).to_f)
          funcs = { "rotw" => turned.(->(s, c) { [f.h * s, -f.w * c, f.w * c, -f.h * s] }),
                    "roth" => turned.(->(s, c) { [-f.h * c, -f.w * s, f.h * c, f.w * s] }) }
          let = lambda do |key, default, names|
            e = T::Expression.new(o.fetch(key, default), [*env.keys, "n", "t"], funcs: funcs)
            raise Error, "rotate: '#{o.fetch(key, default)}' depends on the time" unless (e.used & %w[n t]).empty?

            v = e.call(env)
            unless names.empty?
              v = FFmpeg.whole(v + 0.5, key) if v.finite?
              names.each { |n| env[n] = v.to_f }
            end
            v
          end
          let.("out_w", "iw", %w[out_w ow])
          h = let.("out_h", "ih", %w[out_h oh])
          w = let.("out_w", "iw", %w[out_w ow])
          unless w.to_f.finite? && h.to_f.finite? && w > 0 && w < 16_384 && h > 0 && h < 16_384 && [f.w, f.h].max < 16_384
            raise Error, "rotate to #{w}x#{h}"
          end
          angle = let.("angle", "0", [])
          turn = FFmpeg.whole(angle * 65_536 * 16, "the angle")
          s, c = sine(turn), sine(turn + PI.div(2))
          c0 = background(f, o.fetch("fillcolor", "black"))
          old = f.fork
          sizes(old).each do |(ih, iw), planes|
            sw, sh = f.sub[planes[0]]
            oh, ow = -(-h >> sh), -(-w >> sw)
            turned_by = [[0, [ih, iw], []], [0.5, [iw, ih], %w[transpose hflip]], [1, [ih, iw], %w[hflip vflip]],
                         [1.5, [iw, ih], %w[transpose vflip]]]
                        .find { |q, size, _| (angle - q * Math::PI).abs < 2.0**-23 && [oh, ow] == size }
            if turned_by
              planes.each { |p| f.lines[p].concat(turned_by[2]) }
            else
              f.on(planes, "rotate", turn: [c, s], width: ow, height: oh, bilinear: bool(o, "bilinear", "1"), fill: planes.map { |p| c0[p] })
            end
          end
          f.w, f.h = w, h
          nil
        end

        def shear(f, o)
          shear = floats(o, %w[shx shy], 0, -2, 2)
          c = background(f, o.fetch("fillcolor", "black"))
          bilinear = FFmpeg.choice(o, "interp", "bilinear", { "nearest" => 0, "bilinear" => 1, "0" => 0, "1" => 1 })
          f.sub.each_with_index do |(sw, sh), p|
            f.on([p], "shear", shear: shear, step: [1 << sw, 1 << sh], bilinear: bilinear, fill: c[p])
          end
          nil
        end

        def bt709(rgba)
          r, g, b, a = rgba
          of = ->(k) { (k * 1024 + 0.5).to_i }
          [(of.(0.2126 * 219 / 255) * r + of.(0.7152 * 219 / 255) * g + of.(0.0722 * 219 / 255) * b + 512 + (16 << 10)) >> 10,
           ((-of.(0.11457 * 224 / 255) * r - of.(0.38543 * 224 / 255) * g + of.(0.5 * 224 / 255) * b + 511) >> 10) + 128,
           ((of.(0.5 * 224 / 255) * r - of.(0.45415 * 224 / 255) * g - of.(0.04585 * 224 / 255) * b + 511) >> 10) + 128, a]
        end

        def lenscorrection(f, o)
          center, k = [[%w[cx cy], 0.5, 0], [%w[k1 k2], 0, -1]].map { |ns, d, lo| ns.map { |n| FFmpeg.float_option(o, n, d, lo, 1) } }
          rgba = T.colour(o.fetch("fc", "black@0"))
          c = f.comps.include?("r") ? f.comps.chars.map { |n| "rgba".chars.zip(rgba).to_h[n] } : bt709(rgba)
          bilinear = FFmpeg.choice(o, "i", "nearest", { "nearest" => 0, "bilinear" => 1, "0" => 0, "1" => 1 })
          f.sub.size.times do |p|
            f.on([p], "lenscorrection", center: center.map { |v| repr(v) }, k: k.map { |v| repr(v) }, bilinear: bilinear, fill: c[p])
          end
          nil
        end

        def cubic(d, a = -0.60)
          d = d.abs
          return 1.0 - (a + 3.0) * d * d + (a + 2.0) * d * d * d if d < 1

          d < 2 ? -4.0 * a + 8.0 * a * d - 5.0 * a * d * d + a * d * d * d : 0.0
        end

        def perspective(f, o)
          raise Error, "perspective: eval=frame" unless %w[init 0].include?(o.fetch("eval", "init"))
          raise Error, "perspective: a plane of one row or column" if sizes(f).flat_map(&:first).min < 2

          env = { "W" => f.w.to_f, "H" => f.h.to_f }
          r = [%w[0 0], %w[W 0], %w[0 H], %w[W H]].each_with_index.map do |ds, i|
            %w[x y].zip(ds).map { |k, d| FFmpeg.evaluate("perspective", o.fetch("#{k}#{i}", d), env, %w[in on]) }
          end
          w, h = f.w, f.h
          if FFmpeg.choice(o, "sense", "source", { "source" => 0, "destination" => 1, "0" => 0, "1" => 1 }) == 0
            dx, dy = [0, 1].map { |i| r[0][i] - r[1][i] - r[2][i] + r[3][i] }
            x6 = (dx * (r[2][1] - r[3][1]) - dy * (r[2][0] - r[3][0])) * h
            x7 = (dy * (r[1][0] - r[3][0]) - dx * (r[1][1] - r[3][1])) * w
            q = (r[1][0] - r[3][0]) * (r[2][1] - r[3][1]) - (r[2][0] - r[3][0]) * (r[1][1] - r[3][1])
            m = [0, 1].flat_map { |i| [q * (r[1][i] - r[0][i]) * h + x6 * r[1][i], q * (r[2][i] - r[0][i]) * w + x7 * r[2][i], q * r[0][i] * w * h] } +
                [x6, x7, q * w * h]
          else
            area = ->(a, b, c, d, e, g) { r[a][0] * (r[b][1] - r[c][1]) + r[d][0] * (r[e][1] - r[g][1]) }
            t0 = area.(0, 3, 1, 1, 0, 3) + r[3][0] * (r[1][1] - r[0][1])
            t1 = area.(1, 2, 3, 2, 3, 1) + r[3][0] * (r[1][1] - r[2][1])
            t2 = area.(0, 3, 2, 2, 0, 3) + r[3][0] * (r[2][1] - r[0][1])
            t3 = area.(0, 1, 2, 1, 2, 0) + r[2][0] * (r[0][1] - r[1][1])
            m = [t0 * t1 * w * (r[2][1] - r[0][1]), t0 * t1 * w * (r[0][0] - r[2][0]), t0 * t1 * w * (r[0][1] * r[2][0] - r[0][0] * r[2][1]),
                 t1 * t2 * h * (r[1][1] - r[0][1]), t1 * t2 * h * (r[0][0] - r[1][0]), t1 * t2 * h * (r[0][1] * r[1][0] - r[0][0] * r[1][1]),
                 t1 * t2 * (r[1][1] - r[0][1]) + t0 * t3 * (r[2][1] - r[3][1]), t1 * t2 * (r[0][0] - r[1][0]) + t0 * t3 * (r[3][0] - r[2][0]),
                 t1 * t2 * (r[0][1] * r[1][0] - r[0][0] * r[1][1]) + t0 * t3 * (r[2][0] * r[3][1] - r[2][1] * r[3][0])]
          end
          raise Error, "perspective: corners on one line" unless m.all? { |v| v.to_f.finite? } && m.drop(6).any? { |v| v != 0 }

          table = []
          if FFmpeg.choice(o, "interpolation", "linear", { "linear" => 0, "cubic" => 1, "0" => 0, "1" => 1 }) != 0
            256.times do |i|
              k = (0..3).map { |j| cubic(j - i / 256.0 - 1) }
              total = k.sum
              table.concat(k.map { |v| (2048 * v / total).round(half: :even) })
            end
          end
          sizes(f).each do |_, planes|
            f.on(planes, "perspective", matrix: m.map { |v| repr(v.to_f) }, sub: f.sub[planes[0]].to_a, cubic: table)
          end
          nil
        end

        def displace(fs, o)
          FFmpeg.alike(fs)
          f = fs[0]
          edge = FFmpeg.choice(o, "edge", "smear", EDGES.to_h { |n| [n, n] }.merge(EDGES.each_with_index.to_h { |n, i| [i.to_s, n] }))
          blank = f.comps.include?("r") ? [0] * 4 : [16, 128, 128, 0]
          fs.each(&:flush)
          f.sub.size.times { |p| f.on([p], "displace", others: fs.drop(1), edge: edge, fill: [blank[p]]) }
          f
        end

        def vignette(f, o)
          raise Error, "vignette: eval=frame" unless %w[init 0].include?(o.fetch("eval", "init"))
          raise Error, "vignette: dither=1 goes on from frame to frame; say dither=0" if T.switch(o.fetch("dither", "1"))
          raise Error, "vignette: after a filter for the shape of the pixels" unless f.square

          env = { "w" => f.w.to_f, "h" => f.h.to_f }
          angle, x0, y0 = [["angle", "PI/5"], ["x0", "w/2"], ["y0", "h/2"]].map do |k, d|
            FFmpeg.evaluate("vignette", o.fetch(k, d), env, %w[n pts r t tb])
          end
          raise Error, "vignette: only aspect=1" unless ["1", "1/1"].include?(o.fetch("aspect", "1"))

          angle = [[f32(angle), 0.0].max, f32(Math::PI / 2)].min
          back = FFmpeg.choice(o, "mode", "forward", { "forward" => 0, "backward" => 1, "0" => 0, "1" => 1 })
          chroma = !f.comps.include?("r")
          f.sub.each_with_index do |(sw, sh), p|
            f.on([p], "vignette", place: [angle, x0, y0, 1, 1, f.w, f.h].map { |v| repr(v.to_f) }, step: [1 << sw, 1 << sh],
                                  backward: back, chroma: chroma && [1, 2].include?(p) ? 1 : 0)
          end
          nil
        end

        def deband(f, o)
          n = f.sub.size
          thr = (0..3).map { |i| f32(255 * f32(FFmpeg.float_option(o, "#{i + 1}thr", 0.02, 0.00003, 0.5))).to_i }
          far = FFmpeg.int_option(o, "range", 16, -2**31, 2**31 - 1)
          turn = f32(FFmpeg.float_option(o, "direction", 2 * Math::PI, -2 * Math::PI, 2 * Math::PI))
          blur, both = [%w[blur 1], %w[coupling 0]].map { |k, d| bool(o, k, d) }
          if both != 0 && !%w[yuv444p yuva444p gbrp gbrap].include?(f.fmt)
            raise Error, "deband: coupling would convert #{f.fmt}"
          end

          (both != 0 ? [(0...n).to_a] : (0...n).map { |p| [p] }).each do |planes|
            f.on(planes, "deband", threshold: planes.map { |p| thr[p] }, offset: [far, turn], blur: blur, coupling: both)
          end
          nil
        end

        # av_lfg.
        class Random
          def initialize(seed)
            @state, @index = [0] * 64, 0
            tmp = "\0".b * 16
            8.step(63, 4) do |i|
              tmp = Digest::MD5.digest([seed].pack("V") + i.chr + tmp[5..])
              @state[i, 4] = tmp.unpack("V4")
            end
          end

          def get
            s, i = @state, @index
            s[i & 63] = (s[(i - 24) & 63] + s[(i - 55) & 63]) & 0xffffffff
            @index += 1
            s[i & 63]
          end
        end

        def noise(f, o)
          flags = lambda do |key|
            text = o.fetch(key, "")
            raise Error, "noise: #{key}=#{text}" unless text.split("+", -1).all? { |v| v.empty? || FLAGS.key?(v) }

            text.split("+").reject(&:empty?).uniq.sum { |v| FLAGS[v] }
          end
          seed = FFmpeg.int_option(o, "all_seed", -1, -1, 2**31 - 1)
          strength = FFmpeg.int_option(o, "all_strength", 0, 0, 100)
          flag = flags.("all_flags")
          f.sub.size.times do |p|
            own = strength != 0 ? strength : FFmpeg.int_option(o, "c#{p}_strength", 0, 0, 100)
            how = flag != 0 ? flag : flags.("c#{p}_flags")
            next if own == 0
            raise Error, "noise: the flags t and a go on from frame to frame" if how & 10 != 0

            r = Random.new(((seed >= 0 ? seed : 123_457) + p * 31_415) & 0xffffffff)
            values = []
            j = 0
            rand = ->(n) { (n * r.get / 4_294_967_296.0).to_i }
            5120.times do
              part = [-1, 0, 1, 0][j % 4]
              if how & 1 != 0
                v = rand.(own) - own / 2
                v = (cdiv(v, 2) + part * own * 0.25).to_i if how & 16 != 0
              else
                x1 = w = nil
                loop do
                  x1, x2 = Array.new(2) { 2.0 * r.get / 4_294_967_296.0 - 1.0 }
                  w = x1 * x1 + x2 * x2
                  break if w < 1
                end
                y = x1 * Math.sqrt(-2.0 * Math.log(w) / w) * (own / Math.sqrt(3.0))
                y = y / 2 + part * own * 0.35 if how & 16 != 0
                v = [[f32(y), -128.0].max, 127.0].min.to_i
              end
              values << v
              j += 1 if rand.(6) != 0
            end
            (4096 * 3).times { r.get }
            f.on([p], "noise", noise: values, shift: Array.new(4096) { r.get & 1023 })
          end
          nil
        end

        def gradfun(f, o)
          thresh = f32(32_768 / f32(FFmpeg.float_option(o, "strength", 1.2, 0.51, 64))).to_i
          raise Error, "gradfun: a strength above 32, for which the assembly's 16 bits are too few" if (thresh * 8191) >> 16 < 127

          r = ((FFmpeg.int_option(o, "radius", 16, 4, 32) + 1) & ~1).clamp(4, 32)
          sw, sh = f.sub[-1]
          f.sub.size.times do |p|
            f.on([p], "gradfun", radius: p == 0 ? r : ((((r >> sw) + (r >> sh)) / 2 + 1) & ~1).clamp(4, 32), threshold: thresh)
          end
          nil
        end

        # The second input has the radius of each pixel.
        def varblur(fs, o)
          FFmpeg.alike(fs)
          f = fs[0]
          least = FFmpeg.int_option(o, "min_r", 0, 0, 254)
          most = FFmpeg.int_option(o, "max_r", 8, 1, 255)
          FFmpeg.planes(o, f).each do |p|
            h, w = f.size(p)
            raise Error, "varblur: a plane of #{w}x#{h}" if [w, h].min < 2 || 255 * w * h >= 2**30

            f.on([p], "varblur", others: fs.drop(1), least: least, most: [most, least + 1].max)
          end
          f
        end

        def guided(fs, o)
          FFmpeg.alike(fs)
          f = fs[0]
          sub = FFmpeg.int_option(o, "sub", 4, 2, 64)
          r = FFmpeg.int_option(o, "radius", 3, 1, 20)
          eps = f32(FFmpeg.float_option(o, "eps", 0.01, 0, 1))
          raise Error, "guided: eps below 0.0001, where rounding decides" if eps < 1e-4

          if FFmpeg.choice(o, "mode", "basic", { "basic" => 0, "fast" => 1, "0" => 0, "1" => 1 }) != 0
            r = [r / sub, 1].max
          else
            sub = 1
          end
          if r > 6
            raise Error, "guided: a radius of #{r}, a term for each of #{(2 * r + 1)**2} pixels, whose order decides how the floats are rounded"
          end

          f.sub.size.times do |p|
            f.on([p], "guided", others: fs.drop(1), radius: r, sub: sub, eps: eps) if (FFmpeg.int_option(o, "planes", 1, 0, 15) >> p) & 1 == 1
          end
          f
        end
      end

      filter("rotate", ["gray", "yuv420p", "yuv444p", "gbrp", "gbrap", "rgb24", "bgr24", *RGBA4, "yuva420p", "yuva444p"],
             %w[angle/a out_w/ow out_h/oh fillcolor/c bilinear], &one { |f, o| Warp.rotate(f, o) })
      filter("shear", Warp::GBR, %w[shx shy fillcolor/c interp], &one { |f, o| Warp.shear(f, o) })
      filter("lenscorrection", Warp::GBR, %w[cx cy k1 k2 i fc], &one { |f, o| Warp.lenscorrection(f, o) })
      filter("perspective", Warp::GBR, [*(0..3).flat_map { |i| ["x#{i}", "y#{i}"] }, "interpolation", "sense", "eval"],
             &one { |f, o| Warp.perspective(f, o) })
      filter("displace", [*Warp::GBR, "rgb24", "bgr24", *RGBA4], ["edge", *Warp::THREE]) { |fs, o| Warp.displace(fs, o) }
      filter("vignette", ["gray", *P4, "rgb24", "bgr24"], %w[angle/a x0 y0 mode eval dither aspect], &one { |f, o| Warp.vignette(f, o) })
      filter("deband", Warp::GBR, %w[1thr 2thr 3thr 4thr range/r direction/d blur/b coupling/c], &one { |f, o| Warp.deband(f, o) })
      filter("noise", Warp::GBR.drop(1), %w[all c0 c1 c2 c3].flat_map { |c| ["#{c}_seed", "#{c}_strength/#{c}s", "#{c}_flags/#{c}f"] },
             &one { |f, o| Warp.noise(f, o) })
      filter("gradfun", PLANAR, %w[strength radius], &one { |f, o| Warp.gradfun(f, o) })
      filter("varblur", Warp::GBR, %w[min_r max_r planes]) { |fs, o| Warp.varblur(fs, o) }
      filter("guided", Warp::GBR, %w[radius eps mode sub guidance planes]) { |fs, o| Warp.guided(fs, o) }
      # What only the program notices: whether a frame may be written to, or when it comes.
      filter("perms", [*PLANAR, "rgb24", "bgr24", *ALPHA, "bgr0"], %w[mode seed], &one { |_f, _o| nil })
      filter("fifo", [*PLANAR, "rgb24", "bgr24", *ALPHA, "bgr0"], [], &one { |_f, _o| nil })
    end
  end
end
