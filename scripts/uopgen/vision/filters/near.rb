# frozen_string_literal: true
# Windows of pixels: erosion and the like, the edge detectors, removegrain, cas, pixelize (scripts/vision_filters.py and the
# options of scripts/vision_ffmpeg_filters.py).
require_relative "options"
require_relative "places"
require_relative "several"

module UopGen
  module Vision
    module Ops
      module_function

      # The 3 x 3 pixels around each: border is that of `convolution`, or `neighbor`, that of erosion.
      def around(g, v, border)
        mirrored = { "ffmpeg" => ->(n) { ->(i) { 2 * n - 1 - i } }, "reflect101" => ->(n) { ->(i) { 2 * n - 2 - i } } }
        index = lambda do |n, far|
          [-1, 0, 1].map { |d| clip_index((0...n).map { |i| i + d < n ? (i + d).abs : far.(i + d) }, n) }
        end
        shifted = ->(n) { [-1, 0, 1].map { |d| clip_index((0...n).map { |i| i + d }, n) } }
        rows, cols = case border
                     when "neighbor" then [shifted.(v.h), index.(v.w, mirrored["reflect101"].(v.w))] # rows repeated, columns mirrored
                     when "clamp" then [shifted.(v.h), shifted.(v.w)]
                     else
                       raise Error, "the border #{border}" unless mirrored.key?(border)

                       [v.h, v.w].map { |n| index.(n, mirrored[border].(n)) }
                     end
        rows.flat_map { |r| cols.map { |c| g.pick(g.pick(v, 2, r), 3, c) } }
      end

      # av_clip.
      def between(g, v, lo, hi)
        v = g.min(g.max(v, lo), hi)
        v.lo = [v.lo, 0].max
        v.hi = [v.hi, 255].min
        v
      end

      # Of (measure, image) the image of the least measure, and of equal ones the first.
      def first(g, order)
        n = order.size
        best = nil
        order.each_with_index do |(d, v), i|
          key = g.sum([[d, n * 256], [v, 1]], i * 256)
          best = best.nil? ? key : g.min(best, key)
        end
        best = g.make(best, 0, best.hi, "Max", g.int(best), g.const(0)) # as it is, but host_image.rb cannot always see that
        v = g.sub(best, g.mul(g.shr(best, 8), 256))
        v.lo = 0
        v.hi = 255
        v
      end

      Nodes.written("removegrain", %w[mode rows]) do |g, planes, a|
        v = planes[0]
        mode = a["mode"]
        p = [-1, 0, 1].flat_map { |y| [-1, 0, 1].map { |x| g.pick(g.pick(v, 2, (1 + y)...(v.h - 1 + y)), 3, (1 + x)...(v.w - 1 + x)) } }
        c = p[4]
        n = p[0, 4] + p[5..]
        pairs = (0...4).map { |i| [n[i], n[7 - i]] }
        least = pairs.map { |q| g.min(*q) }
        most = pairs.map { |q| g.max(*q) }
        order = [3, 1, 2, 0] # that of the four lines through the pixel, where two are as good
        half = ->(i, up) { g.shr(g.add(g.add(*pairs[i]), up), 1) }
        lower = ->(list) { list.drop(1).reduce(list[0]) { |m, q| g.min(m, q) } }
        upper = ->(list) { list.drop(1).reduce(list[0]) { |m, q| g.max(m, q) } }
        r = case mode
            when 1 then Ops.between(g, c, lower.(least), upper.(most))
            when 2..4 then Ops.between(g, c, *Ops.sorted(g, n, [mode - 1, 8 - mode]))
            when 5..9
              cut = least.zip(most).map { |lo, hi| Ops.between(g, c, lo, hi) }
              far, wide = { 5 => [1, 0], 6 => [2, 1], 7 => [1, 1], 8 => [1, 2], 9 => [0, 1] }[mode]
              Ops.first(g, order.map { |i| [g.sum([[Ops.distance(g, c, cut[i]), far], [g.sub(most[i], least[i]), wide]]), cut[i]] })
            when 10 then Ops.first(g, [7, 8, 6, 2, 3, 1, 5, 4].map { |i| [Ops.distance(g, c, n[i - 1]), n[i - 1]] })
            when 11, 12 then g.shr(g.sum(p.zip([1, 2, 1, 2, 4, 2, 1, 2, 1]), 8), 4)
            when 13, 14 then Ops.first(g, [1, 2, 0].map { |i| [Ops.distance(g, *pairs[i]), half.(i, 1)] })
            when 15, 16
              mean = g.shr(g.sum([[0, 1], [1, 2], [2, 1], [5, 1], [6, 2], [7, 1]].map { |i, k| [n[i], k] }, 4), 3)
              Ops.first(g, [1, 2, 0].map { |i| [Ops.distance(g, *pairs[i]), Ops.between(g, mean, least[i], most[i])] })
            when 17
              lo = upper.(least)
              hi = lower.(most)
              Ops.between(g, c, g.min(lo, hi), g.max(lo, hi))
            when 18
              Ops.first(g, order.map do |i|
                [g.max(Ops.distance(g, c, pairs[i][0]), Ops.distance(g, c, pairs[i][1])), Ops.between(g, c, least[i], most[i])]
              end)
            when 19 then g.shr(g.sum(n.map { |q| [q, 1] }, 4), 3)
            when 20 then g.div(g.sum(p.map { |q| [q, 1] }, 4), 9)
            when 21, 22
              Ops.between(g, c, lower.((0...4).map { |i| half.(i, mode - 21) }), upper.((0...4).map { |i| half.(i, 1) }))
            else
              moved = [most.map { |q| g.sub(c, q) }, least.map { |q| g.sub(q, c) }].map do |over|
                lines = most.zip(least).map { |h, q| g.sub(h, q) }
                g.clamp(upper.(over.zip(lines).map { |o, w| g.min(o, mode == 23 ? w : g.sub(w, o)) }), 0, 255)
              end
              g.clamp(g.add(g.sub(c, moved[0]), moved[1]))
            end
        r = Ops.overlay(g, [v, g.clamp(r)], 1, 1)
        if a["rows"] != "all" # the other rows stay
          odd = a["rows"] == "odd" ? 1 : 0
          r = g.pick(g.stack(v, r), 2, (0...v.h).map { |y| y % 2 == odd ? y + v.h : y })
        end
        [r]
      end

      Nodes.written("cas", %w[strength]) do |g, planes, a|
        p = Ops.around(g, planes[0], "clamp")
        cross = [1, 3, 4, 5, 7].map { |i| p[i] }
        both = lambda do |how|
          near = cross.drop(1).reduce(cross[0]) { |m, q| g.public_send(how, m, q) }
          far = [0, 2, 6, 8].reduce(near) { |m, i| g.public_send(how, m, p[i]) }
          g.add(near, far)
        end
        lo = both.(:min)
        hi = both.(:max)
        room = g.min(lo, g.add(g.mul(hi, -1), 511))
        amount = (g.real(room) / g.real(g.clamp(hi, 1, 510))).clip(0, 1).sqrt / a["strength"]
        sum = g.sum([1, 3, 5, 7].map { |i| [p[i], 1] })
        [((g.real(sum) * amount + g.real(p[4])) / (amount * 4 + 1)).byte]
      end

      %w[erosion dilation inflate deflate].each do |kind|
        limited = %w[erosion dilation].include?(kind)
        Nodes.written(limited ? "#{kind}_limited" : kind, limited ? %w[coordinates threshold] : %w[threshold]) do |g, planes, a|
          v = planes[0]
          t = [a["threshold"], 255].min
          p = Ops.around(g, v, "neighbor")
          p = p[0, 4] + p[5..]
          if limited
            m = v
            p.each_with_index do |q, i|
              m = kind == "erosion" ? g.min(m, q) : g.max(m, q) if a["coordinates"][i] == 1
            end
          else
            m = p.drop(1).reduce(p[0]) { |s, q| g.add(s, q) }
            m = g.shr(m, 3)
            m = kind == "inflate" ? g.max(m, v) : g.min(m, v)
          end
          if t < 255
            m = %w[erosion deflate].include?(kind) ? g.max(m, g.add(v, -t)) : g.min(m, g.add(v, t))
          end
          [m]
        end
      end

      EDGES = {
        "prewitt" => [[-1, -1, -1, 0, 0, 0, 1, 1, 1], [-1, 0, 1, -1, 0, 1, -1, 0, 1], 1],
        "sobel" => [[-1, -2, -1, 0, 0, 0, 1, 2, 1], [-1, 0, 1, -2, 0, 2, -1, 0, 1], 1],
        "roberts" => [[1, -1, 0, 0, 0, 0, 0, 0, 0], [0, 0, 0, -1, 1, 0, 0, 0, 0], 1],
        "scharr" => [[-47, -162, -47, 0, 0, 0, 47, 162, 47], [-47, 0, 47, -162, 0, 162, -47, 0, 47], 256]
      }.freeze

      # The length of two differences, in float32.
      EDGES.each do |name, (suma, sumb, unit)|
        Nodes.written(name, %w[scale delta border]) do |g, planes, a|
          p = Ops.around(g, planes[0], a["border"])
          x, y = [suma, sumb].map { |w| g.real(g.sum(w.each_with_index.map { |k, i| [p[i], k] })) }
          if unit != 1
            x /= unit
            y /= unit
          end
          [((x.square + y.square).sqrt * a["scale"] + a["delta"]).byte]
        end
      end

      Nodes.written("kirsch", %w[scale delta border]) do |g, planes, a|
        p = Ops.around(g, planes[0], a["border"])
        ring = p[0, 4] + p[5..] # ffmpeg's order, which is not the way around the pixel
        all = g.sum(ring.map { |q| [q, -3] })
        best = nil
        8.times do |i| # 5 for three in a row, -3 for the others
          s = g.add(all, g.mul(g.sum((0...3).map { |j| [ring[(i + j) % 8], 1] }), 8))
          best = best.nil? ? s : g.max(best, s)
        end
        [(g.real(best) * a["scale"] + a["delta"]).byte]
      end

      Nodes.written("pixelize", %w[width height mode]) do |g, planes, a|
        v = planes[0]
        mode = a["mode"]
        whole = []
        [[2, a["height"]], [3, a["width"]]].each do |axis, size|
          n = v.size[axis - 2]
          size = [size, n].min
          at = (0...n).step(size).map { |s| (s...(s + size)).to_a }
          whole << [n / size, n % size, size]
          if mode == "avg"
            v = g.fir(v, axis, at, at.map { |r| r.map { |i| i < n ? 1 : 0 } })
          else
            parts = (0...size).map { |j| g.pick(v, axis, at.map { |r| [r[j], n - 1].min }) }
            v = parts.drop(1).reduce(parts[0]) { |m, q| mode == "min" ? g.min(m, q) : g.max(m, q) }
          end
        end
        if mode == "avg" # the blocks at the right and the lower edge are smaller
          tiles = []
          [[0...whole[0][0], whole[0][2]], [[whole[0][0]], whole[0][1]]].each do |ys, h|
            next if h == 0

            row = [[0...whole[1][0], whole[1][2]], [[whole[1][0]], whole[1][1]]].reject { |_, w| w == 0 }.map do |xs, w|
              g.div(g.pick(g.pick(v, 2, ys), 3, xs), h * w)
            end
            tiles << g.beside(*row.map { |t| g.clamp(t) })
          end
          v = tiles.size == 1 ? tiles[0] : g.stack(*tiles)
        end
        [2, 3].zip(planes[0].size, whole).each { |axis, n, (_, _, size)| v = g.pick(v, axis, (0...n).map { |i| i / size }) }
        [v]
      end
    end

    module FFmpeg
      module Near
        module_function

        def neighbour(f, o, name)
          bits = %w[erosion dilation].include?(name) ? { coordinates: FFmpeg.int_option(o, "coordinates", 255, 0, 255) } : {}
          f.sub.size.times do |p|
            t = FFmpeg.int_option(o, "threshold#{p}", 65_535, 0, 65_535)
            next if t == 0 # ffmpeg copies the plane

            if bits == { coordinates: 255 } && t >= 255
              f.lines[p] << "ff.#{name}"
            else
              f.on([p], bits.empty? ? name : "#{name}_limited", **bits, threshold: [t, 255].min)
            end
          end
          nil
        end

        def edges(f, o, name)
          scale = Vision.f32(FFmpeg.float_option(o, "scale", 1, 0, 65_535))
          delta = Vision.f32(FFmpeg.float_option(o, "delta", 0, -65_535, 65_535))
          if name == "sobel" && (delta < 0 || (scale != 1 && delta != 0)) # the version for AVX-512 rounds once, and makes 255 of -1
            raise Error, "a scale and a delta: the result depends on the processor"
          end

          FFmpeg.planes(o, f).each { |p| f.on([p], name, scale: scale, delta: delta, border: f.like[0]) }
          nil
        end

        def removegrain(f, o)
          modes = (0...f.sub.size).map { |p| FFmpeg.int_option(o, "m#{p}", 0, 0, 24) }
          # that a mode leaves out rows holds for the other planes too
          odd, even = [[14, 16], [13, 15]].map { |both| modes.any? { |m| both.include?(m) } }
          return if odd && even

          modes.each_with_index do |m, p|
            next if m == 0
            raise Error, "a plane of less than 3 rows or columns" if f.size(p).min < 3

            f.on([p], "removegrain", mode: m, rows: odd ? "odd" : even ? "even" : "all")
          end
          nil
        end

        def cas(f, o)
          k = Vision.f32(FFmpeg.float_option(o, "strength", 0, 0, 1))
          step = Vision.f32(Vision.f32(Vision.f32(4.01) - 16.0) * k)
          k = -Vision.f32(16.0 + step)
          planes = FFmpeg.int_option(o, "planes", 7, 0, 15)
          f.sub.size.times { |p| f.on([p], "cas", strength: k) if (planes >> p) & 1 == 1 }
          nil
        end

        def pixelize(f, o)
          w, h = %w[width height].map { |k| FFmpeg.int_option(o, k, 16, 1, 1024) }
          names = { "avg" => "avg", "min" => "min", "max" => "max", "0" => "avg", "1" => "min", "2" => "max" }
          mode = FFmpeg.choice(o, "mode", "avg", names)
          sw, sh = f.sub.size == 3 ? f.sub[-1] : [0, 0]
          w = [1, w >> sw].max
          h = [1, h >> sh].max
          FFmpeg.planes(o, f).each do |p|
            chroma = p == 1 || p == 2
            f.on([p], "pixelize", width: chroma ? w : w << sw, height: chroma ? h : h << sh, mode: mode)
          end
          nil
        end
      end

      thresholds = (0..3).map { |i| "threshold#{i}" }
      %w[erosion dilation].each do |n|
        filter(n, PLANAR, ["coordinates", *thresholds], &one { |f, o| Near.neighbour(f, o, n) })
      end
      %w[inflate deflate].each { |n| filter(n, PLANAR, thresholds, &one { |f, o| Near.neighbour(f, o, n) }) }
      %w[prewitt sobel roberts scharr kirsch].each do |n|
        filter(n, PLANAR, %w[planes scale delta], &one { |f, o| Near.edges(f, o, n) })
      end
      filter("removegrain", PLANAR, (0..3).map { |i| "m#{i}" }, &one { |f, o| Near.removegrain(f, o) })
      filter("cas", PLANAR, %w[strength planes], &one { |f, o| Near.cas(f, o) })
      filter("pixelize", PLANAR, %w[width/w height/h mode/m planes/p], &one { |f, o| Near.pixelize(f, o) })
    end
  end
end
