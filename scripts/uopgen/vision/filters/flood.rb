# frozen_string_literal: true
# ffmpeg's hysteresis and floodfill (a flood fill, Ints.reach) and estdif (Ints.estdif). Their kernels are hand-written in
# targets/host_image.rb.
require_relative "options"

module UopGen
  module Vision
    Nodes.written("hysteresis", %w[threshold]) do |g, planes, a|
      base, alt = planes
      over = ->(v) { g.where("Greater", v, a["threshold"], 1, 0) }
      cand = over.(alt)
      [g.where("Greater", g.reach(g.min(over.(base), cand), cand, true), 0, alt, 0)]
    end

    # All the planes at once: if the seed pixel has the values `from` (-1: whatever it has), the pixels of them that are
    # connected to it get the new ones.
    Nodes.written("floodfill", %w[x y from values]) do |g, planes, a|
      h, w = planes[0].size
      x, y = a.values_at("x", "y")
      same = planes.zip(a["from"]).map do |v, s|
        g.where("Equal", v, s < 0 ? g.pick(g.pick(v, 2, [y] * h), 3, [x] * w) : s, 1, 0)
      end.reduce { |s, t| g.min(s, t) }
      seed = g.plane(Array.new(h) { |r| Array.new(w) { |c| r == y && c == x ? 1 : 0 } })
      got = g.reach(seed, same, false)
      planes.zip(a["values"]).map { |v, d| g.where("Greater", got, 0, d, v) }
    end

    Nodes.written("estdif", %w[tff rslope redge ecost mcost dcost interp]) do |g, planes, a|
      cur = planes[0]
      h, = cur.size
      tff = a["tff"]
      rows = (0...h).to_a
      made = rows.select { |r| r % 2 != tff }
      # a line `by` rows away, moved inwards by twos
      there = lambda do |by|
        made.map do |r|
          r += by
          r += 2 while r < 0
          r -= 2 while r >= h
          r
        end
      end
      lines = [-1, 1, -3, 3, -5, 5].map { |by| g.pick(cur, 2, there.(by)) }
      mine = g.estdif(lines, a.values_at("rslope", "redge", "ecost", "mcost", "dcost", "interp"))
      kept = rows.select { |r| r % 2 == tff }
      both = g.stack(g.pick(cur, 2, kept), mine)
      [g.pick(both, 2, rows.map { |r| r % 2 == tff ? kept.index(r) : kept.size + made.index(r) })]
    end

    module FFmpeg
      module Flood
        module_function

        def hysteresis(fs, o)
          FFmpeg.alike(fs)
          f = fs[0]
          threshold = FFmpeg.int_option(o, "threshold", 0, 0, 65_535)
          FFmpeg.planes(o, f).each { |p| f.on([p], "hysteresis", others: fs.drop(1), threshold: threshold) }
          f
        end

        def floodfill(f, o)
          x, y = %w[x y].map { |k| FFmpeg.int_option(o, k, 0, 0, 65_535) }
          n = f.sub.size
          # a plane beyond those of the format keeps its default; a value the format cannot hold would never leave the pixel
          values = (0...n).map { |i| FFmpeg.int_option(o, "d#{i}", 0, 0, 255) }
          from = (0...n).map { |i| FFmpeg.int_option(o, "s#{i}", 0, -1, 255) }
          return f unless x < f.w && y < f.h # outside of the picture, nothing is filled

          f.on((0...n).to_a, "floodfill", x: x, y: y, from: from, values: values)
          f
        end

        def estdif(f, o)
          mode = FFmpeg.choice(o, "mode", "field", { "frame" => 0, "0" => 0, "field" => 1, "1" => 1 })
          parity = FFmpeg.choice(o, "parity", "auto", Time_::PARITY)
          if FFmpeg.choice(o, "deint", "all", Time_::DEINT) != 0 && !f.interlaced
            raise Error, "a frame that is not interlaced is sent once at twice the rate: say mode=frame" if mode == 1

            return f
          end

          opts = { "rslope" => [1, 1, 15], "redge" => [2, 0, 15], "ecost" => [2, 0, 50], "mcost" => [1, 0, 50], "dcost" => [1, 0, 50] }
                   .to_h { |k, (d, lo, hi)| [k.to_sym, FFmpeg.int_option(o, k, d, lo, hi)] }
          interp = FFmpeg.choice(o, "interp", "4p", { "2p" => 0, "0" => 0, "4p" => 1, "1" => 1, "6p" => 2, "2" => 2 })
          raise Error, "#{f.w}x#{f.h}" if f.sub.any? { |_, sy| -(-f.h >> sy) < 3 }

          top = (parity || f.interlaced || "tff") == "tff" ? 1 : 0
          out = (0...1 + mode).map do |field|
            g = f.fork
            g.sub.size.times { |p| g.on([p], "estdif", tff: field == top ? 1 : 0, interp: interp, **opts) }
            g.field = nil
            g
          end
          out.size > 1 ? Results.new(out) : out[0]
        end
      end

      filter("hysteresis", PLANAR, %w[planes threshold]) { |fs, o| Flood.hysteresis(fs, o) }
      filter("floodfill", %w[gray yuv444p gbrp yuva444p gbrap], %w[x y s0 s1 s2 s3 d0 d1 d2 d3], &one { |f, o| Flood.floodfill(f, o) })
      filter("estdif", PLANAR, %w[mode parity deint rslope redge ecost mcost dcost interp], &one { |f, o| Flood.estdif(f, o) })
    end
  end
end
