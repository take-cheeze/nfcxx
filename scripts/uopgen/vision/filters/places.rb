# frozen_string_literal: true
# Pixels that move, and pixels drawn on them: pad, fillborders, shifts, field, il, pp, boxes, and the operators that put images
# next to each other (scripts/vision_filters.py, and the options of scripts/vision_ffmpeg_filters.py).
require "digest"
require_relative "options"

module UopGen
  module Vision
    module Ops
      module_function

      def join(g, axis, parts)
        return g.beside(*parts) if axis == 3

        parts.drop(1).reduce(parts[0]) { |v, p| g.stack(v, p) }
      end

      def filled(g, h, w, value) = h > 0 && w > 0 ? [g.flat(h, w, value)] : []

      def negative(g, v) = g.add(g.mul(v, -1), 255)

      def pad(g, v, x, y, w, h, c)
        raise Error, "pad: #{v.w}x#{v.h} at #{x},#{y} in #{w}x#{h}" if [x, y].min < 0 || x + v.w > w || y + v.h > h

        v = join(g, 3, filled(g, v.h, x, c) + [v] + filled(g, v.h, w - x - v.w, c))
        join(g, 2, filled(g, y, w, c) + [v] + filled(g, h - y - v.h, w, c))
      end

      # The second image over the first, whose pixels it replaces.
      def overlay(g, planes, x, y)
        v, o = planes
        left = [x, 0].max
        top = [y, 0].max
        right = [x + o.w, v.w].min
        bottom = [y + o.h, v.h].min
        return v if left >= right || top >= bottom

        mid = [g.pick(g.pick(o, 2, (top - y)...(bottom - y)), 3, (left - x)...(right - x))]
        band = g.pick(v, 2, top...bottom)
        row = (left != 0 ? [g.pick(band, 3, 0...left)] : []) + mid + (right < v.w ? [g.pick(band, 3, right...v.w)] : [])
        rows = (top != 0 ? [g.pick(v, 2, 0...top)] : []) + [join(g, 3, row)] + (bottom < v.h ? [g.pick(v, 2, bottom...v.h)] : [])
        join(g, 2, rows)
      end

      Nodes.written("pad", %w[x y width height value]) do |g, planes, a|
        [Ops.pad(g, planes[0], a["x"], a["y"], a["width"], a["height"], a["value"])]
      end
      Nodes.written("overlay", %w[x y]) { |g, planes, a| [Ops.overlay(g, planes, a["x"], a["y"])] }

      # The alpha of each pixel of a plane of h x w that is subsampled by vs, hs (0 or 1), from the alpha of the luma.
      def alpha_of(g, al, h, w, vs, hs)
        return al if vs == 0 && hs == 0

        i = (0...h).map { |k| k << vs }
        j = (0...w).map { |k| k << hs }
        i1 = i.each_with_index.map { |v, k| v + (k < h - 1 ? vs : 0) }
        j1 = j.each_with_index.map { |v, k| v + (k < w - 1 ? hs : 0) }
        rows = g.pick(al, 2, i)
        below = g.pick(al, 2, i1)
        a00 = g.pick(rows, 3, j)
        a01 = g.pick(rows, 3, j1)
        a10 = g.pick(below, 3, j)
        got = g.shr(g.add(g.shr(g.add(a00, a01), 1), g.shr(g.add(a00, a10), 1)), 1)
        return got if !(vs != 0 && hs != 0) || h == 1 || w == 1

        four = g.shr(g.add(g.add(a00, a01), g.add(a10, g.pick(below, 3, j1))), 2)
        inner = g.beside(g.pick(g.pick(four, 2, 0...(h - 1)), 3, 0...(w - 1)), g.pick(g.pick(got, 2, 0...(h - 1)), 3, [w - 1]))
        g.stack(inner, g.pick(got, 2, [h - 1]))
      end

      # The second image, of which the third is the alpha (of the luma's size), blended over the first (vf_overlay.c).
      Nodes.written("alphaover", %w[x y sub premultiplied]) do |g, planes, a|
        v, o, al = planes
        vs, hs = a["sub"]
        x = a["x"]
        y = a["y"]
        left = [x, 0].max
        top = [y, 0].max
        right = [x + o.w, v.w].min
        bottom = [y + o.h, v.h].min
        next [v] if left >= right || top >= bottom

        al = Ops.alpha_of(g, al, o.h, o.w, vs, hs)
        cut = ->(plane, rows, cols) { g.pick(g.pick(plane, 2, rows), 3, cols) }
        al, o = [al, o].map { |p| cut.(p, (top - y)...(bottom - y), (left - x)...(right - x)) }
        under = cut.(v, top...bottom, left...right)
        kind = a["premultiplied"] # 0: straight, else the plane is 1: luma or of planar RGB, 2: chroma, 3: of packed RGB
        d = kind == 2 ? g.add(under, -128) : under
        w = g.mul(d, Ops.negative(g, al))
        w = g.add(w, g.mul(o, al)) if kind == 0
        got = g.shr(g.mul(g.add(w, 128), 257), 16) # FAST_DIV255
        if kind == 0
          got = g.clamp(got)
        elsif kind == 2
          got = g.add(g.clamp(g.add(g.add(got, o), -128), -128, 128), 128)
          got = g.clamp(g.where("Greater", got, 255, 0, got))
        else
          got = g.clamp(g.add(g.add(got, o), kind == 1 ? -16 : 0))
          got = g.where("Equal", al, 0, under, got) if kind == 3
        end
        band = g.pick(v, 2, top...bottom)
        row = (left != 0 ? [g.pick(band, 3, 0...left)] : []) + [got] + (right < v.w ? [g.pick(band, 3, right...v.w)] : [])
        rows = (top != 0 ? [g.pick(v, 2, 0...top)] : []) + [Ops.join(g, 3, row)] +
               (bottom < v.h ? [g.pick(v, 2, bottom...v.h)] : [])
        [Ops.join(g, 2, rows)]
      end

      Nodes.written("swaprect", %w[width height first second]) do |g, planes, a|
        v = planes[0]
        w = a["width"]
        h = a["height"]
        x1, y1 = a["first"]
        x2, y2 = a["second"]
        raise Error, "swaprect: the rectangles overlap" if (x1 - x2).abs < w && (y1 - y2).abs < h

        one, two = [[x1, y1], [x2, y2]].map { |x, y| g.pick(g.pick(v, 2, y...(y + h)), 3, x...(x + w)) }
        v = Ops.overlay(g, [v, two], x1, y1)
        [Ops.overlay(g, [v, one], x2, y2)]
      end

      # Rows (axis 2) or columns (3) of two images by turns. mean: both are the mean of the two.
      Nodes.written("interleave", %w[axis mean]) do |g, planes, a|
        v, q = planes
        n = v.size[a["axis"] - 2]
        if a["mean"] != 0
          [g.pick(g.shr(g.add(v, q), 1), a["axis"], (0...(2 * n)).map { |i| i / 2 })]
        else
          [g.pick(Ops.join(g, a["axis"], [v, q]), a["axis"], (0...(2 * n)).map { |i| i / 2 + i % 2 * n })]
        end
      end

      Nodes.written("chromashift", %w[x y edge]) do |g, planes, a|
        v = planes[0]
        [[2, a["y"]], [3, a["x"]]].each do |axis, d|
          n = v.size[axis - 2]
          at = (0...n).map { |i| i - d }
          v = g.pick(v, axis, a["edge"] == "wrap" ? at.map { |i| i % n } : clip_index(at, n))
        end
        [v]
      end

      # Between the pixels (0) and fill (size).
      def faded(g, v, axis, fill, pos, size)
        dims = axis == 2 ? [1, 1, pos.size, 1] : [1, 1, 1, pos.size]
        t = g.make(v, 0, 255 * 256 * size, "Mul", g.int(v), g.const(pos.map { |p| 256 * (size - p) }, :int32, dims: dims))
        t = g.div(t, size)
        g.clamp(g.shr(g.make(t, 0, t.hi + 255 * 256, "Add", g.int(t),
                             g.const(pos.map { |p| (fill * 256 * p).div(size) }, :int32, dims: dims)), 8))
      end

      Nodes.written("fillborders", %w[left right top bottom mode value]) do |g, planes, a|
        v = planes[0]
        mode = a["mode"]
        c = a["value"]
        if mode == "fixed"
          v = g.pick(g.pick(v, 2, a["top"]...(v.h - a["bottom"])), 3, a["left"]...(v.w - a["right"]))
          next [Ops.pad(g, v, a["left"], a["top"], planes[0].w, planes[0].h, c)]
        end
        if mode == "fade"
          [[2, a["top"], a["bottom"]], [3, a["left"], a["right"]]].each do |axis, lo, hi|
            n = v.size[axis - 2]
            parts = []
            [[0, lo, lo, ->(i) { lo - i }], [lo, n - hi, 0, nil], [n - hi, n, hi, ->(i) { i - (n - hi) }]].each do |i, j, size, pos|
              next unless i < j

              p = g.pick(v, axis, i...j)
              parts << (size != 0 ? Ops.faded(g, p, axis, c, (i...j).map { |k| pos.(k) }, size) : p)
            end
            v = Ops.join(g, axis, parts)
          end
          next [v]
        end
        [[3, a["left"], a["right"]], [2, a["top"], a["bottom"]]].each do |axis, lo, hi|
          n = v.size[axis - 2]
          near, far = {
            "smear" => [->(_i) { lo }, ->(_i) { n - hi - 1 }],
            "mirror" => [->(i) { 2 * lo - 1 - i }, ->(i) { 2 * (n - hi) - 1 - i }],
            "reflect" => [->(i) { 2 * lo - i }, ->(i) { 2 * (n - hi) - 2 - i }],
            "wrap" => [->(i) { n - hi - lo + i }, ->(i) { lo + i - (n - hi) }]
          }.fetch(mode)
          v = g.pick(v, axis, (0...n).map { |i| i < lo ? near.(i) : i >= n - hi ? far.(i) : i })
        end
        [v]
      end

      Nodes.written("field", %w[type]) do |g, planes, a|
        v = planes[0]
        [g.pick(v, 2, (a["type"] == "bottom" ? 1 : 0).step(v.h - 1, 2).to_a)]
      end

      # A deinterlacer of libpostproc (its SSE2 build), down each column.
      Nodes.written("pp", %w[kind]) do |g, planes, a|
        v = planes[0]
        kind = a["kind"]
        first, ahead = { "li" => [5, 5], "md" => [5, 5], "fd" => [5, 6], "lb" => [4, 6], "l5" => [4, 6], "ci" => [6, 8] }.fetch(kind)
        rows = (0...v.h).select { |b| %w[lb l5].include?(kind) || b % 2 == (kind == "ci" ? 0 : 1) }
        at = lambda do |d|
          index = rows.map do |b|
            m = b + d
            y = 8 * (b - first).div(8)
            left = v.h - y < 8 && m - y >= [v.h - y, ahead].max && m - y <= 7
            m < v.h ? [m, 0].max : left ? m - 8 : v.h - 1
          end
          g.pick(v, 2, index)
        end
        avg = ->(x, y) { g.shr(g.add(g.add(x, y), 1), 1) }
        near = avg.(at.(-1), at.(1))
        got = case kind
              when "li" then near
              when "md"
                x, y, z = at.(-1), at.(0), at.(1)
                g.max(g.min(x, y), g.min(g.max(x, y), z))
              when "fd" then g.clamp(g.shr(g.add(g.sub(g.mul(near, 4), avg.(at.(-2), at.(2))), at.(0)), 2))
              when "lb" then avg.(near, at.(0))
              when "l5" then g.clamp(g.shr(g.sub(g.add(g.mul(at.(0), 3), g.mul(near, 2)), avg.(at.(-2), at.(2))), 2))
              else g.clamp(g.sub(near, g.shr(g.sub(avg.(at.(-3), at.(3)), near), 3)))
              end
        place = rows.each_with_index.to_h { |b, i| [b, v.h + i] }
        [g.pick(g.stack(v, got), 2, (0...v.h).map { |b| place.fetch(b, b) })]
      end

      Nodes.written("il", %w[mode swap]) do |g, planes, a|
        v = planes[0]
        raise Error, "il: a plane with an odd number of rows" if v.h.odd?

        half = v.h / 2
        s = a["swap"]
        at = (0...v.h).map do |y|
          case a["mode"]
          when "none" then y ^ s
          when "deinterleave" then y < half ? 2 * y + s : 2 * (y - half) + (1 - s)
          else y % 2 == s ? y / 2 : y / 2 + half
          end
        end
        [g.pick(v, 2, at)]
      end

      # A box or a grid: pixels in it are (1 - alpha) * v + alpha * value, once for each pixel of the luma that a pixel stands for.
      Nodes.written("draw", %w[table rows cols rows_out cols_out]) do |g, planes, a|
        v = planes[0]
        one = g.flat(v.h, v.w, 1)
        times = lambda do |r, c|
          t = g.make(v, r.min, r.max, "Mul", g.int(one), g.const(r, :int32, dims: [1, 1, r.size, 1]))
          g.make(v, r.min * c.min, r.max * c.max, "Mul", g.int(t), g.const(c, :int32, dims: [1, 1, 1, c.size]))
        end
        n = g.sub(times.(a["rows"], a["cols"]), times.(a["rows_out"], a["cols_out"]))
        n.lo = 0
        now = v
        [n.hi, 4].min.times do |i|
          break if a["table"] == [a["table"][0]] * 256 && i != 0

          now = g.table(a["table"], now)
          v = g.where("Greater", n, i, now, v)
        end
        [v]
      end

      # Rows and columns by their numbers ([-1]: all) of images one below the other.
      Nodes.written("pick", %w[rows cols]) do |g, planes, a|
        v = Ops.join(g, 2, planes)
        [[2, a["rows"]], [3, a["cols"]]].each { |axis, index| v = g.pick(v, axis, index) unless index == [-1] }
        [v]
      end
    end

    module FFmpeg
      # av_lfg.
      class Lfg
        def initialize(seed)
          @state = [0] * 64
          @index = 0
          tmp = "\0".b * 16
          (8...64).step(4) do |i|
            tmp = [seed].pack("V") + i.chr(Encoding::BINARY) + tmp.byteslice(5, 11)
            tmp = Digest::MD5.digest(tmp)
            @state[i, 4] = tmp.unpack("V4")
          end
        end

        def get
          s = @state
          i = @index
          s[i & 63] = (s[(i - 24) & 63] + s[(i - 55) & 63]) & 0xffffffff
          @index += 1
          s[i & 63]
        end
      end

      module Places
        module_function

        def pick(fs, p, rows: [-1], cols: [-1]) = fs[0].on([p], "pick", others: fs.drop(1), rows: rows.map(&:to_i), cols: cols.map(&:to_i))

        def pad(f, o)
          if !%w[init 0].include?(o.fetch("eval", "init")) || Text.number(o.fetch("aspect", "0").tr(":", "/")) != 0
            raise Error, "eval=frame, or an aspect"
          end

          sw, sh = f.sub[-1]
          env = { "in_w" => f.w.to_f, "iw" => f.w.to_f, "in_h" => f.h.to_f, "ih" => f.h.to_f, "a" => f.w.to_f / f.h,
                  "hsub" => (1 << sw).to_f, "vsub" => (1 << sh).to_f }
          %w[out_w ow out_h oh x y].each { |k| env[k] = Float::NAN }
          let = lambda do |key, default, names, none|
            v = FFmpeg.evaluate("pad", o.fetch(key, default), env)
            n = none.nil? && v.nan? ? 0 : FFmpeg.whole(v, key)
            names.each { |k| env[k] = none ? (n != 0 ? n : none || 0).to_f : v }
            n != 0 ? n : none || 0
          end
          width = o.fetch("width", "iw")
          let.("width", "iw", %w[out_w ow], width == "0" ? f.w : nil) unless /\b(ow|oh|out_w|out_h)\b/.match?(width)
          h = let.("height", "ih", %w[out_h oh], f.h)
          w = let.("width", "iw", %w[out_w ow], f.w)
          let.("x", "0", %w[x], nil) unless /\by\b/.match?(o.fetch("x", "0"))
          y = FFmpeg.whole(FFmpeg.evaluate("pad", o.fetch("y", "0"), env), "y")
          env["y"] = y.to_f
          x = FFmpeg.whole(FFmpeg.evaluate("pad", o.fetch("x", "0"), env), "x")
          x = Tables.c_div(w - f.w, 2) if x < 0 || x + f.w > w
          y = Tables.c_div(h - f.h, 2) if y < 0 || y + f.h > h
          w = w >> sw << sw
          h = h >> sh << sh
          x = x >> sw << sw
          y = y >> sh << sh
          raise Error, "#{f.w}x#{f.h} at #{x},#{y} in #{w}x#{h}" if w < f.w || h < f.h || x < 0 || y < 0 || x + f.w > w || y + f.h > h

          c = fill(f, Text.colour(o.fetch("color", "black")))
          raise Error, "#{f.w}x#{f.h} of #{f.fmt}: the last pixels depend on how ffmpeg keeps the frame" if f.w % (1 << sw) != 0 || f.h % (1 << sh) != 0
          return if [w, h] == [f.w, f.h]

          f.sub.each_with_index { |(a, b), p| f.on([p], "pad", x: x >> a, y: y >> b, width: w >> a, height: h >> b, value: c[p]) }
          f.w = w
          f.h = h
          nil
        end

        # What drawutils makes of a colour, for each plane.
        def fill(f, rgba)
          r, g, b = rgba[0, 3].map { |v| v / 255.0 }
          return f.comps.chars.map { |c| rgba["rgba".index(c)] } if f.comps.include?("r")

          kr, kg, kb = 0.299, 0.587, 0.114
          y = kr * r + kg * g + kb * b
          yuv = [y * 219 / 255 + 16.0 / 255, (b - y) / (2 * (1 - kb)) * 224 / 255 + 128.0 / 255,
                 (r - y) / (2 * (1 - kr)) * 224 / 255 + 128.0 / 255]
          [*yuv.map { |v| (v * 255 + 0.5).to_i }, rgba[3]].first(f.sub.size)
        end

        # RGB_TO_Y_CCIR and the others.
        def ccir(rgba)
          r, g, b = rgba[0, 3]
          y, u, v = [[[0.299, 0.587, 0.114], 219], [[0.16874, 0.33126, 0.5], 224], [[0.5, 0.41869, 0.08131], 224]].map do |ks, m|
            ks.map { |k| (k * m / 255 * 1024 + 0.5).to_i }
          end
          [(y[0] * r + y[1] * g + y[2] * b + 512 + (16 << 10)) >> 10, ((-u[0] * r - u[1] * g + u[2] * b + 511) >> 10) + 128,
           ((v[0] * r - v[1] * g - v[2] * b + 511) >> 10) + 128]
        end

        def fillborders(f, o)
          sides = %w[left right top bottom].map { |k| FFmpeg.int_option(o, k, 0, 0, 2**31 - 1) }
          names = %w[smear mirror fixed reflect wrap fade margins]
          table = names.to_h { |n| [n, n] }.merge(names.each_with_index.to_h { |n, i| [i.to_s, n] })
          mode = FFmpeg.choice(o, "mode", "smear", table)
          raise Error, "mode=margins" if mode == "margins"

          rgba = Text.colour(o.fetch("color", "black"))
          c = f.fmt == "gbrp" ? f.comps.chars.map { |k| rgba["rgb".index(k)] } : ccir(rgba)
          f.sub.each_with_index do |(sw, sh), p|
            a = sides[0] >> sw
            b = sides[1] >> sw
            t = sides[2] >> sh
            e = sides[3] >> sh
            h, w = f.size(p)
            if w < a + b || h < t + e || w <= [a, b].max || h <= [t, e].max || w < 2 * [a, b].max || h < 2 * [t, e].max || w == a + b || h == t + e
              raise Error, "borders that are wider than half of the plane #{w}x#{h}"
            end
            if %w[mirror reflect wrap].include?(mode) && [[a, b, w], [t, e, h]].any? { |i, j, n| i + j + [i, j].max + 1 > n }
              raise Error, "borders made from what is a border itself, in a plane #{w}x#{h}"
            end

            f.on([p], "fillborders", left: a, right: b, top: t, bottom: e, mode: mode, value: c[p]) if a != 0 || b != 0 || t != 0 || e != 0
          end
          nil
        end

        def shift(f, o, planes)
          edge = FFmpeg.choice(o, "edge", "smear", { "smear" => "smear", "wrap" => "wrap", "0" => "smear", "1" => "wrap" })
          planes.each do |p, k|
            x, y = %w[h v].map { |a| FFmpeg.int_option(o, k + a, 0, -255, 255) }
            h, w = f.size(p)
            raise Error, "a shift that is more than the plane" if edge == "wrap" && (x.abs > w || y.abs > h)

            f.on([p], "chromashift", x: x, y: y, edge: edge) if x != 0 || y != 0
          end
          nil
        end

        def scroll(f, o)
          if FFmpeg.float_option(o, "horizontal", 0, -1, 1) != 0 || FFmpeg.float_option(o, "vertical", 0, -1, 1) != 0
            raise Error, "a speed: what the frame is depends on the time"
          end

          x, y = [["hpos", f.w], ["vpos", f.h]].map do |k, n|
            v = Vision.f32(Vision.f32(1.0 - Vision.f32(FFmpeg.float_option(o, k, 0, 0, 1))) * n)
            v.remainder(n).to_i
          end
          f.sub.each_with_index do |(sw, sh), p|
            f.on([p], "chromashift", x: -x >> sw, y: -y >> sh, edge: "wrap") if x != 0 || y != 0
          end
          nil
        end

        def swaprect(f, o)
          env = { "w" => f.w.to_f, "h" => f.h.to_f, "a" => Vision.f32(f.w.to_f / f.h) }
          w, h, x1, y1, x2, y2 = [["w", "w/2"], ["h", "h/2"], ["x1", "w/2"], ["y1", "h/2"], ["x2", "0"], ["y2", "0"]].map do |k, d|
            FFmpeg.whole(FFmpeg.evaluate("swaprect", o.fetch(k, d), env, %w[n t pos sar dar]), k)
          end
          x1, x2 = [x1, x2].map { |v| [[v, 0].max, f.w - 1].min }
          y1, y2 = [y1, y2].map { |v| [[v, 0].max, f.h - 1].min }
          ow, oh = w, h
          w = [w, f.w - [x1, x2].max].min
          h = [h, f.h - [y1, y2].max].min
          raise Error, "a rectangle of #{w}x#{h}" if w <= 0 || h <= 0

          f.sub.each_with_index do |(sw, sh), p|
            size = [[w, sw], [h, sh]].map { |v, s| -(-v >> s) }
            next if size != [[ow, sw], [oh, sh]].map { |v, s| -(-v >> s) } # it does not fit: the plane stays

            one = [x1 >> sw, y1 >> sh]
            two = [x2 >> sw, y2 >> sh]
            raise Error, "rectangles that overlap" if (one[0] - two[0]).abs < size[0] && (one[1] - two[1]).abs < size[1]

            f.on([p], "swaprect", width: size[0], height: size[1], first: one, second: two)
          end
          nil
        end

        def swapuv(f, _o)
          f.flush
          f.names[1], f.names[2] = f.names[2], f.names[1]
          nil
        end

        def shuffleplanes(f, o)
          m = (0...4).map { |i| FFmpeg.int_option(o, "map#{i}", i, 0, 3) }
          chroma = f.sub.size == 3 && f.sub[1] != [0, 0]
          if m.each_with_index.any? { |k, i| k >= f.sub.size || (chroma && [1, 2].include?(i) != [1, 2].include?(k)) }
            raise Error, "these maps would convert #{f.fmt} (map3 counts too)"
          end

          f.flush
          f.names = m.first(f.sub.size).map { |k| f.names[k] }
          nil
        end

        def extractplanes(f, o)
          names = o.fetch("planes", "r").split("+", -1)
          comps = f.fmt == "gray" ? "y" : f.comps
          if names.uniq.size != names.size || names.any? { |k| k.size != 1 || !comps.include?(k) }
            raise Error, "planes #{names.join('+')} of #{f.fmt}"
          end

          f.flush
          names.sort_by { |k| "yuvrgba".index(k) }.map do |k|
            g = f.fork
            p = comps.index(k)
            h, w = f.size(p)
            g.be("gray", w, h)
            g.names = [f.names[p]]
            g
          end
        end

        def field(f, o)
          kind = FFmpeg.choice(o, "type", "top", { "top" => "top", "bottom" => "bottom", "0" => "top", "1" => "bottom" })
          h = (f.h + (kind == "top" ? 1 : 0)) / 2
          f.sub.each_with_index do |(_, sh), p|
            rows = f.size(p)[0]
            raise Error, "#{f.h} rows of #{f.fmt}" if (rows + (kind == "top" ? 1 : 0)) / 2 != -(-h >> sh)

            f.on([p], "field", type: kind)
          end
          f.h = h
          nil
        end

        def il(f, o)
          modes = { "none" => "none", "i" => "interleave", "interleave" => "interleave", "d" => "deinterleave", "deinterleave" => "deinterleave" }
          if (0...f.sub.size).any? { |p| f.size(p)[0].odd? }
            raise Error, "a plane with an odd number of rows: the last one is not written"
          end

          f.sub.size.times do |p|
            k = p == 0 || %w[rgb24 bgr24].include?(f.fmt) ? "luma" : "chroma"
            mode = FFmpeg.choice(o, "#{k}_mode", "none", modes)
            swap = Text.switch(o.fetch("#{k}_swap", "0"))
            f.on([p], "il", mode: mode, swap: swap ? 1 : 0) if mode != "none" || swap
          end
          nil
        end

        PP = { "lb" => "linblenddeint", "li" => "linipoldeint", "ci" => "cubicipoldeint", "md" => "mediandeint",
               "fd" => "ffmpegdeint", "l5" => "lowpass5" }.freeze

        def pp(f, o)
          text = o.fetch("subfilters", "de")
          chosen = [[], []] # on the luma, on the chroma
          text.split(/[,\/]/).reject(&:empty?).each do |token|
            name, *options = token.split(/[|:]/).reject(&:empty?)
            raise Error, "subfilters=#{text}" unless name

            on = !name.start_with?("-")
            name = name.delete_prefix("-")
            kind = PP.find { |k, long| name == k || name == long }&.first
            unless kind && (options - %w[a autoq c chrom y nochrom n noluma]).empty?
              raise Error, "subfilters=#{text}: of libpostproc only the deinterlacers (#{PP.keys.join(', ')}) are supported"
            end

            [%w[n noluma], %w[y nochrom]].each_with_index do |off, k|
              chosen[k].delete(kind)
              chosen[k] << kind if on && (options & off).empty?
            end
          end
          raise Error, "subfilters=#{text}: one deinterlacer at a time" if chosen.map(&:size).max > 1
          if f.h < 16 || f.h % (1 << f.sub[-1][1]) != 0
            raise Error, "#{f.h} rows of #{f.fmt}: fewer than 16, or a last row of the chroma that is not written"
          end

          f.sub.size.times do |p|
            chosen[p > 0 ? 1 : 0].each do |kind|
              if kind == "l5" && p != 0 && ((f.w + 7) / 8 * 8 >> f.sub[p][0]) % 8 != 0
                raise Error, "lowpass5 of #{f.fmt} #{f.w} wide: the buffers of the chroma columns overlap"
              end

              f.on([p], "pp", kind: kind)
            end
          end
          nil
        end

        def fieldorder(f, o)
          raise Error, "it would convert #{f.fmt}" if f.sub.any? { |_, sh| sh != 0 }

          want = FFmpeg.choice(o, "order", "tff", { "tff" => "tff", "bff" => "bff", "1" => "tff", "0" => "bff" })
          return if [nil, want].include?(f.interlaced)
          raise Error, "#{f.h} rows" if f.h < 3

          rows = (0...f.h).map do |y|
            want == "tff" ? (y + 1 < f.h ? y + 1 : y - 2) : (y > 0 ? y - 1 : 2)
          end
          f.sub.size.times { |p| pick([f], p, rows: rows) }
          f.field = want
          nil
        end

        def shufflepixels(f, o)
          inverse = FFmpeg.choice(o, "direction", "forward", { "forward" => 0, "inverse" => 1, "0" => 0, "1" => 1 })
          axis = FFmpeg.choice(o, "mode", "horizontal", { "horizontal" => 3, "0" => 3, "vertical" => 2, "1" => 2 })
          size = axis == 3 ? FFmpeg.int_option(o, "width", 10, 1, 8000) : FFmpeg.int_option(o, "height", 10, 1, 8000)
          seed = FFmpeg.int_option(o, "seed", -1, -1, 2**32 - 1)
          raise Error, "a random seed: give one" if seed < 0

          n = axis == 3 ? f.w : f.h
          blocks = -(-n / size)
          r = Lfg.new(seed)
          at = 0
          used = {}
          out = [0] * n
          while at < n
            k = r.get % blocks
            next if used[k]

            used[k] = true
            width = [size, inverse != 0 ? n - at : n - k * size].min
            width.times do |i|
              a, b = inverse != 0 ? [k * size + i, at + i] : [at + i, k * size + i]
              raise Error, "#{n} pixels in blocks of #{size}: the last one is written behind the frame" if a >= n

              out[a] = b
            end
            at += width
          end
          f.sub.size.times { |p| pick([f], p, **{ (axis == 3 ? :cols : :rows) => out }) }
          nil
        end

        # x, y, w, h and the thickness: each may depend on the others, so they are worked out six times.
        def drawn_box(f, o, name)
          sw, sh = f.sub[-1]
          env = { "in_h" => f.h.to_f, "ih" => f.h.to_f, "in_w" => f.w.to_f, "iw" => f.w.to_f, "hsub" => sw.to_f, "vsub" => sh.to_f }
          %w[x y h w t fill].each { |k| env[k] = Float::NAN }
          part = ->(v) { v.finite? ? v.to_i : 0 }
          6.times do
            [["x", "0", -> { f.w }], ["y", "0", -> { f.h }], ["w", "0", -> { f.w - part.(env["x"]) }],
             ["h", "0", -> { f.h - part.(env["y"]) }], ["t", name == "drawbox" ? "3" : "1", -> { 2**31 - 1 }]].each do |k, default, most|
              env["fill"] = env["max"] = most.call.to_f
              env[k] = FFmpeg.evaluate(name, o.fetch(k, default), env)
            end
          end
          x, y, w, h, t = %w[x y w h t].map { |k| FFmpeg.whole(env[k], k) }
          [x, y, w > 0 ? w : f.w, h > 0 ? h : f.h, t]
        end

        def draw(f, o, name)
          x, y, w, h, t = drawn_box(f, o, name)
          rows = (0...f.h).to_a
          cols = (0...f.w).to_a
          if name == "drawbox"
            row = rows.map { |r| r >= y && r < y + h }
            col = cols.map { |c| c >= x && c < x + w }
            row_out = rows.map { |r| row[r] && r - y >= t && y + h - 1 - r >= t }
            col_out = cols.map { |c| col[c] && c - x >= t && x + w - 1 - c >= t }
          else
            raise Error, "#{name}: a grid of size 0" if w == 0 || h == 0

            row = rows.map { true }
            col = cols.map { true }
            row_out = rows.map { |r| (r - y) % h >= t }
            col_out = cols.map { |c| (c - x) % w >= t }
          end
          invert = o.fetch("color", "black") == "invert"
          rgba = invert ? [0, 0, 0, 255] : Text.colour(o.fetch("color", "black"))
          f.sub.each_with_index do |(sw, sh), p|
            next if invert && p != 0 && P4.include?(f.fmt)

            table = if invert
                      (0..255).map { |v| 255 - v }
                    elsif P4.include?(f.fmt)
                      a = rgba[3] / 255.0
                      c = ccir(rgba)[p]
                      (0..255).map { |v| ((1 - a) * v + a * c).truncate }
                    else
                      a = Vision.f32(rgba[3] / 255.0)
                      c = rgba["rgb".index(f.comps[p])]
                      one = Vision.f32(1.0 - a)
                      (0..255).map { |v| Vision.f32(Vision.f32(one * v) + Vision.f32(a * c)).truncate }
                    end
            count = ->(m, s) { m.map { |v| v ? 1 : 0 }.each_slice(1 << s).map(&:sum) }
            f.on([p], "draw", table: table, rows: count.(row, sh), cols: count.(col, sw), rows_out: count.(row_out, sh),
                              cols_out: count.(col_out, sw))
          end
          nil
        end
      end
    end
  end
end

module UopGen
  module Vision
    module FFmpeg
      filter("pad", ALL, %w[width/w height/h x y color eval aspect], &one { |f, o| Places.pad(f, o) })
      filter("fillborders", PLANAR, %w[left right top bottom mode color], &one { |f, o| Places.fillborders(f, o) })
      filter("chromashift", P4, %w[cbh cbv crh crv edge], &one { |f, o| Places.shift(f, o, [[1, "cb"], [2, "cr"]]) })
      filter("rgbashift", %w[gbrp], %w[rh rv gh gv bh bv ah av edge], &one { |f, o| Places.shift(f, o, [[0, "g"], [1, "b"], [2, "r"]]) })
      filter("scroll", PLANAR, %w[horizontal/h vertical/v hpos vpos], &one { |f, o| Places.scroll(f, o) })
      filter("swaprect", ALL, %w[w h x1 y1 x2 y2], &one { |f, o| Places.swaprect(f, o) })
      filter("swapuv", P4, [], &one { |f, o| Places.swapuv(f, o) })
      filter("shuffleplanes", PLANAR, %w[map0 map1 map2 map3], &one { |f, o| Places.shuffleplanes(f, o) })
      filter("extractplanes", [*ALL, *ALPHA], %w[planes], &one { |f, o| Places.extractplanes(f, o) })
      filter("field", ALL, %w[type], &one { |f, o| Places.field(f, o) })
      filter("il", ALL, %w[luma_mode/l chroma_mode/c alpha_mode/a luma_swap/ls chroma_swap/cs alpha_swap/as], &one { |f, o| Places.il(f, o) })
      filter("pp", %w[gray yuv420p yuv422p yuv444p yuv440p gbrp], %w[subfilters], &one { |f, o| Places.pp(f, o) })
      %w[drawbox drawgrid].each do |name|
        filter(name, [*P4, "rgb24", "bgr24"], %w[x y w/width h/height color/c t/thickness replace], &one { |f, o| Places.draw(f, o, name) })
      end
      filter("fieldorder", ALL, %w[order], &one { |f, o| Places.fieldorder(f, o) })
      filter("shufflepixels", %w[gray gbrp yuv444p], %w[direction/d mode/m width/w height/h seed/s], &one { |f, o| Places.shufflepixels(f, o) })
    end
  end
end
