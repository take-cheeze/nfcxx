# frozen_string_literal: true
# ffmpeg's filters that count the pixels of each value: histeq, midequalizer, histogram, waveform, vectorscope and thistogram
# (scripts/vision_filters_counts.py and vision_ffmpeg_counts.py). The counts are Ints#counts.
require_relative "options"

module UopGen
  module Vision
    module Counted
      module_function

      def counts(g, v, bins = 256)
        c = g.counts(v, bins)
        c.hi = v.h * v.w
        c
      end

      # For each value, how many pixels have at most that.
      def sums(g, v) = g.clamp(g.cumsum(counts(g, v), 3), 0, v.h * v.w)

      def numbers(g, values) = g.cols(values, 1)

      # The sum, the least or the largest of all of an image, as an image of one pixel
      def whole_plane(g, v, how)
        [3, 2].each do |axis|
          while (n = v.size[axis - 2]) > 1
            half = (n + 1) / 2
            a, b = [(0...half).to_a, (half...n).to_a + [n - 1] * (n % 2)].map { |index| g.pick(v, axis, index) }
            v = g.public_send(how == "min" ? :min : :max, a, b)
          end
        end
        v
      end

      # An image of one pixel, at every place of an image like `like`.
      def spread(g, v, like) = g.pick(g.pick(v, 2, [0] * like.h), 3, [0] * like.w)

      # The low byte of (2^32 + product) / low, for product < 0 and low of 1..255.
      def wrapped(g, product, low)
        whole, rest = [->(a, k) { a / k % 256 }, ->(a, k) { a % k }].map do |f|
          g.taken(numbers(g, (0...256).map { |k| f.(2**32, [k, 1].max) }), low)
        end
        less = g.sub(g.clamp(g.mul(product, -1), 0, -product.lo), rest)
        up = g.add(less, g.add(low, -1))
        q = g.add(g.sub(whole, g.over(g.clamp(up, 0, up.hi), low)), 256 * (1 - product.lo.div(256)))
        g.clamp(g.sub(q, g.mul(g.shr(q, 8), 256)))
      end

      def join(g, images, beside)
        return images[0] if images.size == 1
        return g.beside(*images) if beside

        images.drop(1).reduce(images[0]) { |out, v| g.stack(out, v) }
      end

      def histeq(g, planes, a)
        r, gr, b = planes[0, 3]
        n = r.h * r.w
        raise Error, "histeq: the frame is too large" if n * a["intensity"] >= 2**31

        luma = g.shr(g.sum([[r, 55], [gr, 182], [b, 19]]), 8)
        lut = g.div(g.mul(sums(g, luma), a["intensity"]), n)
        strength = a["strength"]
        linear = (0...256).map { |x| ((255 - strength) <=> 0) * ((255 - strength).abs * x / 255) }
        lut = g.add(g.div(g.mul(lut, strength), 255), numbers(g, linear))
        at = g.taken(lut, luma)
        top = g.max(g.max(r, gr), b)
        low = g.clamp(luma, 1, 255)
        over = g.sub(g.mul(top, at), g.mul(low, 256))
        top = g.clamp(top, 1, 255)
        out = [r, gr, b].map do |c|
          clipped = g.over(g.mul(c, 255), top, 255)
          product = g.mul(c, at)
          scaled = g.over(g.clamp(product, 0, 65_535), low, 255)
          scaled = g.where("Greater", g.mul(product, -1), 0, wrapped(g, product, low), scaled) if at.lo < 0
          g.where("Equal", luma, 0, 0, g.where("Greater", over, -1, clipped, scaled))
        end
        out + planes.drop(3).map { luma }
      end

      def midequalizer(g, planes, _a)
        v, other = planes
        one = sums(g, v)
        two = sums(g, other)
        at = numbers(g, [0] * 256)
        [128, 64, 32, 16, 8, 4, 2, 1].each do |step|
          at = g.where("Greater", one, g.taken(two, g.add(at, step - 1)), g.add(at, step), at)
        end
        at = g.where("Greater", one, g.taken(two, at), g.add(at, 1), at)
        table = g.clamp(g.shr(g.add(numbers(g, (0...256).to_a), at), 1))
        [g.taken(table, v)]
      end

      def histogram(g, planes, a)
        level, scale, display = a.values_at("level", "scale", "display")
        fg, bg, mid = a.values_at("fg", "bg", "mid")
        y = g.rows((0...level).to_a, 256)
        x = g.cols((0...256).to_a, level)
        ramp = g.cols((0...256).to_a, scale)
        tops = a["order"].map do |p|
          v = planes[p]
          n = v.h * v.w
          raise Error, "histogram: the frame is too large" if n * (level + 1) >= 2**31

          c = counts(g, v)
          most = spread(g, whole_plane(g, c, "max"), c)
          most = g.clamp(most, 1, n)
          up = g.over(g.add(g.mul(c, level), g.add(most, -1)), most, level)
          g.taken(g.add(g.mul(up, -1), level), x)
        end
        (0...3).map do |l|
          if display == 0
            top = g.flat(level, 256, bg[l])
            a["order"].zip(tops) { |p, t| top = g.where("Greater", t, y, top, 255) if p == l }
            p = a["order"][-1]
            g.stack(top, p == l ? ramp : g.flat(scale, 256, mid))
          else
            parts = a["order"].zip(tops).map do |p, t|
              g.stack(g.where("Greater", t, y, g.flat(level, 256, bg[3 * p + l]), fg[3 * p + l]),
                      p == l ? ramp : g.flat(scale, 256, mid))
            end
            join(g, parts, display == 1)
          end
        end
      end

      def waveform(g, planes, a)
        w, h, row, display = a.values_at("w", "h", "row", "display")
        row = row != 0
        level = a["mirror"] != 0 ? 255.downto(0).to_a : (0...256).to_a
        bg = a["bg"]
        hists = a["order"].map do |p|
          v = planes[p]
          sw = v.w < w ? 1 : 0
          sh = v.h < h ? 1 : 0
          raise Error, "waveform: an odd size with subsampled chroma" if v.w << sw != w || v.h << sh != h

          if row
            c = counts(g, g.add(g.rows((0...v.h).map { |i| i * 256 }, v.w), v), 256 * v.h)
            got = g.taken(c, g.add(g.rows((0...h).map { |i| (i >> sh) * 256 }, 256), g.cols(level, h)))
            got = g.clamp(got, 0, v.w)
          else
            c = counts(g, g.add(g.mul(v, v.w), g.cols((0...v.w).to_a, v.h)), 256 * v.w)
            got = g.taken(c, g.add(g.rows(level.map { |l| l * v.w }, w), g.cols((0...w).map { |i| i >> sw }, 256)))
            got = g.clamp(got, 0, v.h)
          end
          base = display == 0 ? bg[p] : 0
          g.clamp(g.add(g.mul(got, a["intensity"]), base))
        end
        size = hists[0].size
        beside = (display == 1) == row
        (0...bg.size).map do |q|
          if display == 0
            a["order"].include?(q) ? hists[a["order"].index(q)] : g.flat(*size, bg[q])
          elsif a["rgb"] != 0
            join(g, a["order"].zip(hists).map { |p, s| p == q ? s : g.flat(*size, 0) }, beside)
          elsif q == 0
            join(g, hists, beside)
          else # the tint, which is the chroma's background too
            n = hists.size
            g.flat(size[0] * (beside ? 1 : n), size[1] * (beside ? n : 1), 127)
          end
        end
      end

      def vectorscope(g, planes, a)
        x, y, mode, rgb = a.values_at("x", "y", "mode", "rgb")
        rgb = rgb != 0
        pd = 3 - x - y
        u = planes[x]
        v = planes[y]
        raise Error, "vectorscope: components of two sizes" unless u.size == v.size

        c = counts(g, g.add(g.mul(v, 256), u), 65_536)
        col = g.cols((0...256).to_a, 256)
        up = g.rows(255.downto(0).to_a, 256)
        n = g.taken(c, g.add(g.mul(up, 256), col))
        seen = g.clamp(g.mul(n, a["intensity"]))
        bg = rgb ? [0, 0, 0] : [0, 128, 128]
        out = [nil] * 3
        grid = ->(&f) { g.plane(255.downto(0).map { |i| (0...256).map { |j| f.(i, j) } }) }
        case mode
        when "tint"
          out[pd] = seen
          [x, y].each { |k| out[k] = rgb ? seen : g.where("Greater", seen, 0, 127, 128) }
        when "color", "color5"
          empty = mode == "color" ? 128 : grid.() { |i, j| (128 * Math.sqrt(2) - Math.hypot(i - 128, j - 128)).to_i & 255 }
          out[pd] = g.where("Greater", seen, 0, seen, empty)
          out[x] = g.where("Greater", seen, 0, bg[x], col)
          out[y] = g.where("Greater", seen, 0, bg[y], up)
        else
          if mode == "color2"
            what = grid.() { |i, j| rgb ? [i + j, 255].min : ((128 - j).abs + (128 - i).abs) & 255 }
            out[pd] = g.where("Greater", n, 0, what, 0)
          else
            out[pd] = seen
          end
          out[x] = g.where("Greater", n, 0, col, bg[x])
          out[y] = g.where("Greater", n, 0, up, bg[y])
        end
        out
      end

      def thistogram(g, planes, a)
        state = planes[-5..]
        planes = planes[0...-5]
        width, display, slide = a.values_at("width", "display", "slide")
        n = a["order"].size
        w = width * (display == 1 ? n : 1)
        h = 256 * (display == 2 ? n : 1)
        seen = g.add(state[3], g.mul(state[4], 256))
        x = g.clamp(g.add(seen, -1), 0, 65_535)
        there = g.taken(seen, g.flat(h, w, 0))
        out = (0...3).map { |p| g.where("Greater", there, 0, state[p], g.flat(h, w, a["bg"][p])) }
        at = g.taken(g.clamp(x, 0, width - 1), g.flat(h, w, 0))
        at = g.flat(h, w, 0) if slide == 2
        a["order"].each_with_index do |p, m|
          c = counts(g, planes[p])
          most = g.clamp(spread(g, whole_plane(g, c, "max"), c), 1, planes[p].h * planes[p].w)
          raise Error, "thistogram: the frame is too large" if planes[p].h * planes[p].w * 255 >= 2**31

          start = a["start"][p]
          value = g.clamp(g.add((g.real(g.mul(c, 255 - start)) / g.real(most)).lrint, start), 0, 255)
          top = 256 * m * (display == 2 ? 1 : 0)
          left = width * m * (display == 1 ? 1 : 0)
          if slide == 2
            out[p] = g.beside(g.pick(out[p], 3, (1...w).to_a), g.pick(out[p], 3, [w - 1])) if w > 1
            left = w - 1
          elsif slide == 3
            out[p] = g.beside(g.pick(out[p], 3, [0]), g.pick(out[p], 3, (0...(w - 1)).to_a)) if w > 1
          end
          rows = (0...h).to_a
          column = g.taken(value, g.rows(rows.map { |r| (255 - (r - top)).clamp(0, 255) }, w))
          cond = g.cols((0...w).map { |i| i - left }, h)
          cond = g.sub(cond, at) if slide < 2
          here = g.where("Equal", cond, 0, column, out[p])
          out[p] = g.where("Greater", g.rows(rows.map { |r| r >= top && r < top + 256 ? 1 : 0 }, w), 0, here, out[p])
        end
        following = g.add(x, 1)
        following = g.where("Greater", following, width - 1, 0, following)
        stored = g.add(following, 1)
        stored = g.where("Greater", following, 0, stored, 0) if slide == 0
        high = g.shr(stored, 8)
        [*out, *out, g.clamp(g.sub(stored, g.mul(high, 256))), g.clamp(high)]
      end
    end

    { "histeq" => %w[strength intensity], "midequalizer" => [], "histogram" => %w[level scale display order fg bg mid],
      "waveform" => %w[w h row display mirror intensity order bg rgb], "vectorscope" => %w[x y mode intensity rgb],
      "thistogram" => %w[width display slide order bg start] }.each do |name, attrs|
      Nodes.written(name, attrs) { |g, planes, a| Counted.public_send(name, g, planes, a) }
    end

    module FFmpeg
      SHOWN = %w[yuv420p yuv422p yuv444p gray gbrp].freeze

      module Counting
        module_function

        def f32(o, key, default) = Vision.f32(FFmpeg.float_option(o, key, default, 0, 1))

        def histeq(f, o)
          FFmpeg.choice(o, "antibanding", "none", { "none" => 0, "0" => 0 })
          planes = "rgb".chars.map { |c| f.comps.index(c) } + (f.comps.include?("a") ? [f.comps.index("a")] : [])
          raise Error, "histeq: the fourth byte of #{f.fmt}" if f.comps.include?("x")

          f.on(planes, "histeq", strength: Vision.f32(f32(o, "strength", 0.2) * 1000).to_i,
                                 intensity: Vision.f32(f32(o, "intensity", 0.21) * 1000).to_i)
          nil
        end

        def midequalizer(fs, o)
          FFmpeg.alike(fs)
          f = fs[0]
          raise Error, "midequalizer: more than 2^24 pixels, which ffmpeg counts in float" if f.w * f.h > 2**24

          FFmpeg.planes(o, f).each { |p| f.on([p], "midequalizer", others: fs.drop(1)) }
          f
        end

        # A filter that makes a picture of its own from all planes of the frame.
        def replace(f, name, fmt, size, **attrs)
          f.flush
          outs = Array.new(fmt == "gray" ? 1 : 3) { f.name! }
          f.node!(name, f.names, outs, **attrs)
          f.names = outs
          f.be(fmt, *size)
        end

        def components(f, bits)
          comps = f.comps.include?("r") ? "rgb" : f.fmt == "gray" ? "y" : "yuv"
          order = comps.chars.each_with_index.filter_map { |c, k| (f.fmt == "gray" ? 0 : f.comps.index(c)) if (bits >> k) & 1 == 1 }
          raise Error, "no component is shown" if order.empty?

          order
        end

        def out_format(f) = f.comps.include?("r") ? "gbrp" : "yuv444p"

        def histogram_colours(f, o, display)
          names = %w[whiteonblack blackonwhite whiteongray blackongray coloronblack coloronwhite colorongray blackoncolor
                     whiteoncolor grayoncolor].each_with_index.to_h
          mode = FFmpeg.choice(o, "colors_mode", "whiteonblack", names.merge(names.values.to_h { |v| [v.to_s, v] }))
          rgb = f.comps.include?("r")
          black, white = rgb ? [[0, 0, 0], [255, 255, 255]] : [[0, 127, 127], [255, 127, 127]]
          gray = [127] * 3
          red, green, blue = rgb ? [[255, 0, 0], [0, 255, 0], [0, 0, 255]] : [[127, 127, 255], [255, 127, 127], [127, 255, 127]]
          by_plane = rgb ? [red, green, blue] : [green, blue, red]
          inverted = rgb ? [red, green, blue] : [[0, 127, 127], blue, red]
          fg = [white] * 3
          bg = [black] * 3
          if display != 0
            fg, bg = bg, fg if [1, 3, 5, 7].include?(mode)
            bg = [gray] * 3 if [2, 3, 6].include?(mode)
            fg = by_plane if [4, 6].include?(mode)
            fg = inverted if mode == 5
            bg = by_plane if mode == 7
            bg = inverted if [8, 9].include?(mode)
            fg = [gray] * 3 if mode == 9
          end
          [fg, bg]
        end

        def thistogram(f, o)
          width = FFmpeg.int_option(o, "width", 0, 0, 8192)
          width = f.w if width == 0
          display = FFmpeg.choice(o, "display_mode", "stack", { "overlay" => 0, "0" => 0, "parade" => 1, "1" => 1, "stack" => 2, "2" => 2 })
          FFmpeg.choice(o, "levels_mode", "linear", { "linear" => 0, "0" => 0 })
          raise Error, "thistogram: envelope" if FFmpeg::T.switch(o.fetch("envelope", "0"))

          slides = { "frame" => 0, "0" => 0, "replace" => 1, "1" => 1, "scroll" => 2, "2" => 2, "rscroll" => 3, "3" => 3 }
          slide = FFmpeg.choice(o, "slide", "replace", slides)
          order = components(f, FFmpeg.int_option(o, "components", 7, 1, 15))
          n = order.size
          raise Error, "thistogram: scroll of a parade, which writes outside of its rows" if slide == 2 && display == 1 && n > 1

          rgb = f.comps.include?("r")
          bg = rgb ? [0, 0, 0] : [0, 127, 127]
          w = width * (display == 1 ? n : 1)
          h = 256 * (display == 2 ? n : 1)
          fmt = out_format(f)
          picture = Array.new(3) { f.state([h, w]) }
          column = Array.new(2) { f.state([1, 1]) }
          states = [*picture, *column]
          f.flush
          outs = Array.new(3) { f.name! }
          f.node!("thistogram", [*f.names, *states.map(&:first)], [*outs, *states.map(&:last)], width: width, display: display,
                                                                                               slide: slide, order: order, bg: bg,
                                                                                               start: rgb ? [0, 0, 0] : [0, 128, 128])
          f.names = outs
          f.be(fmt, w, h)
          nil
        end

        def waveform(f, o)
          FFmpeg.choice(o, "filter", "lowpass", { "lowpass" => 0, "0" => 0 })
          FFmpeg.choice(o, "envelope", "none", { "none" => 0, "0" => 0 })
          FFmpeg.choice(o, "graticule", "none", { "none" => 0, "0" => 0 })
          FFmpeg.choice(o, "fitmode", "none", { "none" => 0, "0" => 0, "size" => 1, "1" => 1 })
          raise Error, "waveform: tint0 and tint1 are not supported" if o.key?("tint0") || o.key?("tint1")

          row = FFmpeg.choice(o, "mode", "column", { "row" => 1, "0" => 1, "column" => 0, "1" => 0 })
          display = FFmpeg.choice(o, "display", "stack", { "overlay" => 0, "0" => 0, "stack" => 1, "1" => 1, "parade" => 2, "2" => 2 })
          mirror = FFmpeg::T.switch(o.fetch("mirror", "1")) ? 1 : 0
          intensity = Vision.f32(f32(o, "intensity", 0.04) * 255).to_i
          order = components(f, FFmpeg.int_option(o, "components", 1, 1, 15))
          rgb = f.comps.include?("r") ? 1 : 0
          bg = f.fmt == "gray" ? [0] : rgb == 1 ? [0, 0, 0] : [0, 127, 127]
          n = order.size
          w, h = row == 1 ? [256, f.h] : [f.w, 256]
          if display != 0
            (display == 1) == (row == 1) ? w *= n : h *= n
          end
          fmt = f.fmt == "gray" ? "gray" : out_format(f)
          replace(f, "waveform", fmt, [w, h], w: f.w, h: f.h, row: row, display: display, mirror: mirror, intensity: intensity,
                                                order: order, bg: bg, rgb: rgb)
          f.full = true
          nil
        end

        def vectorscope(f, o)
          FFmpeg.choice(o, "envelope", "none", { "none" => 0, "0" => 0 })
          FFmpeg.choice(o, "graticule", "none", { "none" => 0, "0" => 0 })
          [["lthreshold", 0], ["hthreshold", 1], ["tint0", 0], ["tint1", 0]].each do |key, only|
            raise Error, "vectorscope: #{key} is not supported" if FFmpeg.float_option(o, key, only, -1, 1) != only
          end
          modes = { "tint" => "tint", "gray" => "tint", "0" => "tint", "color" => "color", "1" => "color", "color2" => "color2",
                    "2" => "color2", "color3" => "color3", "3" => "color3", "color5" => "color5", "5" => "color5" }
          mode = FFmpeg.choice(o, "mode", "gray", modes)
          x = FFmpeg.int_option(o, "x", 1, 0, 2)
          y = FFmpeg.int_option(o, "y", 2, 0, 2)
          rgb = f.comps.include?("r") ? 1 : 0
          if x == y || f.fmt == "gray" || (%w[tint color2 color3].include?(mode) && [x, y].sort.uniq != [1, 2])
            raise Error, "vectorscope: mode #{mode} of the components #{x} and #{y} of #{f.fmt}"
          end

          replace(f, "vectorscope", out_format(f), [256, 256], x: x, y: y, mode: mode,
                                                               intensity: Vision.f32(f32(o, "intensity", 0.004) * 255).to_i, rgb: rgb)
          nil
        end

        def histogram(f, o)
          level = FFmpeg.int_option(o, "level_height", 200, 50, 2048)
          scale = FFmpeg.int_option(o, "scale_height", 12, 0, 40)
          raise Error, "histogram: scale_height=0" if scale == 0

          display = FFmpeg.choice(o, "display_mode", "stack", { "overlay" => 0, "0" => 0, "parade" => 1, "1" => 1, "stack" => 2, "2" => 2 })
          FFmpeg.choice(o, "levels_mode", "linear", { "linear" => 0, "0" => 0 })
          fg, bg = histogram_colours(f, o, display)
          order = components(f, FFmpeg.int_option(o, "components", 7, 1, 15))
          rgb = f.comps.include?("r")
          n = order.size
          w = 256 * (display == 1 ? n : 1)
          h = (level + scale) * (display == 2 ? n : 1)
          replace(f, "histogram", out_format(f), [w, h], level: level, scale: scale, display: display, order: order,
                                                         fg: fg.flatten, bg: bg.flatten, mid: rgb ? 0 : 127)
          nil
        end
      end

      filter("histeq", %w[rgb24 bgr24 argb rgba abgr bgra], %w[strength intensity antibanding], &one { |f, o| Counting.histeq(f, o) })
      filter("midequalizer", SHOWN, ["planes"]) { |fs, o| Counting.midequalizer(fs, o) }
      filter("waveform", SHOWN, ["mode/m", "intensity/i", "mirror/r", "display/d", "components/c", "envelope/e", "filter/f",
                                 "graticule/g", "opacity/o", "flags/fl", "scale/s", "bgopacity/b", "tint0/t0", "tint1/t1",
                                 "fitmode/fm", "input"], &one { |f, o| Counting.waveform(f, o) })
      filter("vectorscope", %w[yuv420p yuv422p yuv444p gbrp],
             ["mode/m", "x", "y", "intensity/i", "envelope/e", "graticule/g", "opacity/o", "flags/f", "bgopacity/b", "lthreshold/l",
              "hthreshold/h", "colorspace/c", "tint0/t0", "tint1/t1"], &one { |f, o| Counting.vectorscope(f, o) })
      filter("histogram", SHOWN, ["level_height", "scale_height", "display_mode/d", "levels_mode/m", "components/c",
                                  "fgopacity/f", "bgopacity/b", "colors_mode/l"], &one { |f, o| Counting.histogram(f, o) })
      filter("thistogram", SHOWN, ["width/w", "display_mode/d", "levels_mode/m", "components/c", "bgopacity/b", "envelope/e",
                                   "ecolor/ec", "slide"], &one { |f, o| Counting.thistogram(f, o) })
    end
  end
end
