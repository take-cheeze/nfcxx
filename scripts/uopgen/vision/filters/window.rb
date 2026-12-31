# frozen_string_literal: true
# Filters over a window of pixels: boxblur, avgblur, unsharp, median. The operators on planes (scripts/vision_filters.py) and
# their options (scripts/vision_ffmpeg_filters.py).
require_relative "options"

module UopGen
  module Vision
    module Ops
      module_function

      def clip_index(at, n) = at.map { |i| i.clamp(0, n - 1) }

      def window(g, v, axis, radius, weights, reflect = false)
        n = v.size[axis - 2]
        at = (0...n).map do |i|
          (-radius..radius).map do |d|
            j = i + d
            next j unless reflect

            j < 0 ? -1 - j : j >= n ? 2 * n - 1 - j : j
          end
        end
        g.fir(v, axis, at, Array.new(n, weights))
      end

      def comb(n, k) = (1..k).reduce(1) { |c, i| c * (n - k + i) / i }

      Nodes.written("boxblur", %w[radius power]) do |g, planes, a|
        v = planes[0]
        r = a["radius"]
        n = 2 * r + 1
        raise Error, "boxblur: the radius #{r} for #{v.w}x#{v.h}" if r < 0 || 2 * r > v.size.min

        inv = ((1 << 16) + n / 2) / n
        [3, 2].each do |axis|
          a["power"].times do
            v = g.shr(g.add(g.mul(Ops.window(g, v, axis, r, [1] * n, true), inv), 1 << 15), 16)
            v = g.clamp(v)
          end
        end
        [v]
      end

      Nodes.written("avgblur", %w[radius_x radius_y]) do |g, planes, a|
        v, x, y = planes[0], a["radius_x"], a["radius_y"]
        v = Ops.window(g, Ops.window(g, v, 2, y, [1] * (2 * y + 1)), 3, x, [1] * (2 * x + 1))
        [g.div(v, (2 * x + 1) * (2 * y + 1))]
      end

      Nodes.written("unsharp", %w[size_x size_y amount]) do |g, planes, a|
        v = planes[0]
        bits = 0
        soft = v
        [[2, a["size_y"]], [3, a["size_x"]]].each do |axis, n|
          soft = Ops.window(g, soft, axis, n / 2, (0...n).map { |i| Ops.comb(n - 1, i) })
          bits += n - 1
        end
        soft = g.shr(g.add(soft, 1 << (bits - 1)), bits)
        [g.clamp(g.add(v, g.shr(g.mul(g.sub(v, soft), a["amount"]), 16)))]
      end

      # Of 3 x 3.
      Nodes.written("median") do |g, planes, _a|
        v = planes[0]
        rows, cols = v.size.map { |n| [-1, 0, 1].map { |d| Ops.clip_index((0...n).map { |i| i + d }, n) } }
        p = rows.flat_map { |r| cols.map { |c| g.pick(g.pick(v, 2, r), 3, c) } }
        [[1, 2], [4, 5], [7, 8], [0, 1], [3, 4], [6, 7], [1, 2], [4, 5], [7, 8], [0, 3], [5, 8], [4, 7], [3, 6], [1, 4], [2, 5],
         [4, 7], [4, 2], [6, 4], [4, 2]].each { |i, j| p[i], p[j] = g.min(p[i], p[j]), g.max(p[i], p[j]) }
        [p[4]]
      end
    end

    module FFmpeg
      module Window_
        module_function

        def boxblur(f, o)
          sw, sh = f.sub.size == 3 ? f.sub[-1] : [0, 0]
          env = { "w" => f.w.to_f, "h" => f.h.to_f, "cw" => -(-f.w >> sw).to_f, "ch" => -(-f.h >> sh).to_f,
                  "hsub" => (1 << sw).to_f, "vsub" => (1 << sh).to_f }
          luma = o.fetch("luma_radius", "2")
          power = FFmpeg.int_option(o, "luma_power", 2, 0, 64)
          chroma = FFmpeg.int_option(o, "chroma_power", -1, -1, 64)
          f.sub.size.times do |p|
            r = FFmpeg.whole(FFmpeg.evaluate("boxblur", p != 0 ? o.fetch("chroma_radius", luma) : luma, env), "a radius")
            n = p != 0 ? (chroma < 0 ? power : chroma) : power
            raise Error, "the radius #{r} for a plane of #{f.size(p).inspect}" if r < 0 || 2 * r > f.size(p).min

            f.on([p], "boxblur", radius: r, power: n) if r != 0 && n != 0
          end
          nil
        end

        def avgblur(f, o)
          x = FFmpeg.int_option(o, "sizeX", 1, 1, 1024)
          y = FFmpeg.int_option(o, "sizeY", 0, 0, 1024)
          h, w = f.size(f.sub.size > 1 ? 1 : 0)
          FFmpeg.planes(o, f).each { |p| f.on([p], "avgblur", radius_x: [w / 2, x].min, radius_y: [h / 2, y == 0 ? x : y].min) }
          nil
        end

        def unsharp(f, o)
          r = FFmpeg.int_option(o, "luma_msize_y", 5, 3, 23) / 2
          raise Error, "#{f.h} rows: ffmpeg divides them into 0 parts and writes none" if f.h < 4 * r

          3.times do |p|
            k = p != 0 ? "chroma" : "luma"
            x, y = %w[x y].map { |a| FFmpeg.int_option(o, "#{k}_msize_#{a}", 5, 3, 23) }
            amount = (Vision.f32(FFmpeg.float_option(o, "#{k}_amount", p != 0 ? 0 : 1, -2, 5)) * 65_536).to_i
            raise Error, "the window #{x}x#{y}" if x.even? || y.even? || (x / 2 + y / 2) * 2 > 25

            next if amount == 0
            raise Error, "the window #{x}x#{y} leaves 32 bits" if (x / 2 + y / 2) * 2 > 22

            f.on([p], "unsharp", size_x: x, size_y: y, amount: amount)
          end
          nil
        end

        def median(f, o)
          if FFmpeg.int_option(o, "radius", 1, 1, 127) != 1 || FFmpeg.int_option(o, "radiusV", 0, 0, 127) > 1 ||
             FFmpeg.float_option(o, "percentile", 0.5, 0, 1) != 0.5
            raise Error, "only the median of 3x3"
          end

          FFmpeg.planes(o, f).each { |p| f.on([p], "median") }
          nil
        end
      end

      sharp = %w[luma chroma alpha].flat_map { |k| [%w[msize_x x], %w[msize_y y], %w[amount a]].map { |n, s| "#{k}_#{n}/#{k[0]}#{s}" } }
      blur = %w[luma chroma alpha].flat_map { |k| %w[radius power].map { |n| "#{k}_#{n}/#{k[0]}#{n[0]}" } }
      filter("boxblur", PLANAR, blur, &one { |f, o| Window_.boxblur(f, o) })
      filter("avgblur", PLANAR, %w[sizeX planes sizeY], &one { |f, o| Window_.avgblur(f, o) })
      filter("unsharp", P4, sharp, &one { |f, o| Window_.unsharp(f, o) })
      filter("median", PLANAR, %w[radius planes radiusV percentile], &one { |f, o| Window_.median(f, o) })
    end
  end
end
