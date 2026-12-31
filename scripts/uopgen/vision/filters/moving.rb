# frozen_string_literal: true
# ffmpeg's video sources whose picture changes with time, and allrgb and allyuv.
# Their frames are drawn here and are inputs of the model (its property `drawn`). A plane is a binary String of bytes, or
# while it is drawn an Array, row after row.
#   picture(name, args, fmt, layout) -> [[w, h], full, matrix, seconds or nil, draw]; draw.() is an Enumerator of the planes
require "digest"
require "json"

module UopGen
  module Vision
    module Moving
      T = FFmpeg::T
      COMMON = %w[size/s rate/r duration/d sar].freeze
      # name => [positional options, the formats the graph may say behind it, whether it must say one]
      MOVING = {
        "testsrc" => [[*COMMON, "decimals/n"], ["rgb24"], false],
        "testsrc2" => [[*COMMON, "alpha"], %w[gray yuv420p yuv422p yuv440p yuv444p yuva420p yuva422p yuva444p rgb24 bgr24 rgba
                                              bgra argb abgr gbrp gbrap], true],
        "allrgb" => [["rate/r", "duration/d", "sar"], ["rgb24"], false],
        "allyuv" => [["rate/r", "duration/d", "sar"], %w[yuv444p gbrp], true],
        "cellauto" => [["filename/f", "pattern/p", "rate/r", "size/s", "rule", "random_fill_ratio/ratio", "random_seed/seed",
                        "scroll", "start_full/full", "stitch"], ["gray"], true],
        "life" => [["filename/f", "size/s", "rate/r", "rule", "random_fill_ratio/ratio", "random_seed/seed", "stitch", "mold",
                    "life_color", "death_color", "mold_color"], %w[gray rgb24], true],
        "sierpinski" => [["size/s", "rate/r", "seed", "jump", "type"], ["rgb24"], true],
        "gradients" => [["size/s", "rate/r", *(0...8).map { |i| "c#{i}" }, "x0", "y0", "x1", "y1", "nb_colors/n", "seed",
                         "duration/d", "speed", "type/t"], ["rgba"], false],
        "mptestsrc" => [["rate/r", "duration/d", "test/t", "max_frames/m"], ["yuv420p"], false],
        "mandelbrot" => [["size/s", "rate/r", "maxiter", "start_x", "start_y", "start_scale", "end_scale", "end_pts", "bailout",
                          "morphxf", "morphyf", "morphamp", "outer", "inner"], ["rgb24"], true]
      }.freeze
      # the most pixels of a picture
      MOST = 1 << 24
      U32 = 0xffffffff

      # avpriv_vga16_font of libavutil/xga_font_data.c, the characters that testsrc2 writes: 16 rows of 8 bits
      FONT = "0123456789: .".chars.zip(%w[
        00003c66c3c3dbdbc3c3663c00000000 00001838781818181818187e00000000 00007cc6060c183060c0c6fe00000000
        00007cc606063c060606c67c00000000 00000c1c3c6cccfe0c0c0c1e00000000 0000fec0c0c0fc060606c67c00000000
        00003860c0c0fcc6c6c6c67c00000000 0000fec606060c183030303000000000 00007cc6c6c67cc6c6c6c67c00000000
        00007cc6c6c67e0606060c7800000000 00000000181800000018180000000000 00000000000000000000000000000000
        00000000000000000000181800000000]).to_h { |c, h| [c, [h].pack("H*").bytes] }.freeze

      module_function

      def pack(a) = a.pack("C*")

      # av_lfg_init and av_lfg_get.
      class Lfg
        def initialize(seed)
          @state = [0] * 64
          @index = 0
          tmp = "\0".b * 16
          8.step(63, 4) do |i|
            tmp = Digest::MD5.digest([seed, i].pack("L<C") + tmp.byteslice(5, 11))
            @state[i, 4] = tmp.unpack("L<4")
          end
        end

        def get
          s, i = @state, @index
          s[i & 63] = (s[(i - 24) & 63] + s[(i - 55) & 63]) & U32
          @index += 1
          s[i & 63]
        end
      end

      def seed(o, key = "random_seed")
        v = Sources.int(o, key, -1, -1, U32)
        raise Error, "a random seed: give seed=" if v == -1

        v
      end

      def number(o, key, default, lo, hi)
        v = begin
          o.key?(key) ? Float(o[key]) : default
        rescue ArgumentError
          raise Error, "#{key}=#{o[key]}: a number"
        end
        raise Error, "#{key}=#{o[key]}" unless v >= lo && v <= hi

        v
      end

      # av_rescale: a * b / c rounded to the nearest, halves away from 0.
      def rescale(a, b, c)
        q = ((a * b).abs + c.div(2)).div(c)
        a * b >= 0 ? q : -q
      end

      def frames = Enumerator.new { |y| yield y }

      # --- testsrc

      SEGMENTS = [[1, 0, 5, 1], [1, 6, 5, 1], [1, 12, 5, 1], [0, 1, 1, 5], [0, 7, 1, 5], [6, 1, 1, 5], [6, 7, 1, 5]].freeze
      DIGITS = [0x7d, 0x60, 0x37, 0x67, 0x6a, 0x4f, 0x5f, 0x61, 0x7f, 0x6f].freeze

      def box(plane, w, h, top, rows, left, cols, v)
        line = [v] * [[cols, w - left].min, 0].max
        (top...[top + rows, h].min).each { |y| plane[y * w + left, line.size] = line }
      end

      def testsrc(o, w, h)
        step = 1 / Sources.rate(o) # the time base
        decimals = Sources.int(o, "decimals", 0, 0, 17)
        bars = Array.new(w, 0)
        colour = rest = 0
        w.times do |x|
          bars[x] = colour
          rest += 8
          if rest >= w
            rest -= w
            colour += 1
          end
        end
        radius = (w + h).div(4)
        still = Array.new(3) { Array.new(w * h, 0) }
        h.times do |y|
          w.times do |x|
            quad = (w * w).div(4) + (h * h).div(4) - radius * radius + y * (1 - h) + y * (y - 1) + x * (1 - w) + x * (x - 1)
            c = quad < 0 ? bars[x] ^ 7 : bars[x]
            3.times { |k| still[k][y * w + x] = c >> k & 1 == 1 ? 255 : 0 }
          end
        end
        grads = []
        grad = rgrad = 0
        w.times do
          grads << grad
          grad += 1536.div(w)
          rgrad += 1536 % w
          if rgrad >= 1536
            grad += 1
            rgrad -= 1536
          end
        end
        top = (h * 3).div(4)
        seg = w.div(80)

        lambda do
          frames do |out|
            n = 0
            loop do
              a = still.map(&:dup)
              gs = grads.map { |g| (g + (256 * n * step.numerator).div(step.denominator) % 1536) % 1536 }
              r = gs.map { |g| g < 256 || g >= 1280 ? 255 : g >= 512 && g < 1024 ? 0 : g < 512 ? 511 - g : g - 1024 }
              green = gs.map { |g| g >= 1024 ? 0 : g >= 256 && g < 768 ? 255 : g < 256 ? g : 1023 - g }
              b = gs.map { |g| g < 512 ? 0 : g >= 768 && g < 1280 ? 255 : g < 768 ? g - 512 : 1535 - g }
              (top...[top + h.div(8) + 1, h].min).each { |y| [r, green, b].each_with_index { |row, p| a[p][y * w, w] = row } }
              # the digits
              if seg >= 1 && h >= 13 * seg && step.to_f * n * 10.0**decimals < 2**31 - 1
                second = (n * step.numerator * 10**decimals).div(step.denominator)
                at = w - (w - seg * 64).div(2)
                row = (h - seg * 13).div(2)
                8.times do
                  at -= 8 * seg
                  a.each { |p| box(p, w, h, row, 13 * seg, at, 8 * seg, 0) }
                  SEGMENTS.each_with_index do |(sx, sy, sw, sh), k|
                    next unless DIGITS[second % 10] >> k & 1 == 1

                    a.each { |p| box(p, w, h, row + sy * seg, sh * seg, at + sx * seg, sw * seg, 255) }
                  end
                  second = second.div(10)
                  break if second == 0
                end
              end
              out << a.map { |p| pack(p) }
              n += 1
            end
          end
        end
      end

      # --- testsrc2 (and drawutils.c)

      # ff_draw_color: the value of each component.
      def draw_colour(comps, rgba)
        rgbad = rgba.map { |v| v / 255.0 }
        cs = comps.chars
        if comps.include?("r")
          v = "rgb".chars.zip(rgbad[0, 3]).to_h
          values = cs.map { |c| v[c] }
        else
          cr, cg, cb = 0.299, 0.587, 0.114
          bs = 0.5 / (cb - 1.0)
          rs = 0.5 / (cr - 1.0)
          table = [[cr, cg, cb], [bs * cr, bs * cg, 0.5], [0.5, rs * cg, rs * cb]]
          yuv = table.map { |m| rgbad[0] * m[0] + rgbad[1] * m[1] + rgbad[2] * m[2] }
          values = cs.zip(yuv).first([cs.size, yuv.size].min).map do |c, x|
            x *= ("uv".include?(c) ? 224.0 : 219.0) / 255.0
            x + ("uv".include?(c) ? 128.0 : 16.0) / 255.0
          end
          values += [nil] * [cs.size - values.size, 0].max
        end
        cs.zip(values).map { |c, x| c == "a" ? rgba[3] : (x * 255 + 0.5).to_i }
      end

      # subsampling_bounds: [the pixels before the first whole block, whole blocks, pixels behind the last one]
      def bounds(sub, x, w)
        mask = (1 << sub) - 1
        start = [-x & mask, w].min
        w -= start
        [start, w >> sub, w & mask]
      end

      # The places of a Python slice lo:hi of n
      def slice(lo, hi, n)
        lo, hi = [lo, hi].map { |v| (v < 0 ? v + n : v).clamp(0, n) }
        lo...[lo, hi].max
      end

      class Canvas
        attr_reader :planes

        def initialize(comps, sub, w, h)
          @comps, @sub, @w, @h = comps, sub, w, h
          @sizes = sub.map { |sw, sh| [-(-h >> sh), -(-w >> sw)] }
          @planes = @sizes.map { |ph, pw| Array.new(ph * pw, 0) }
        end

        def fill(argb, x, y, w, h)
          values = Moving.draw_colour(@comps, [argb >> 16 & 255, argb >> 8 & 255, argb & 255, argb >> 24])
          @planes.each_with_index do |p, i|
            sw, sh = @sub[i]
            ph, pw = @sizes[i]
            wp, hp = -(-w >> sw), -(-h >> sh)
            cols = Moving.slice(x >> sw, (x >> sw) + wp, pw)
            line = [values[i]] * cols.size
            Moving.slice(y >> sh, (y >> sh) + hp, ph).each { |r| p[r * pw + cols.begin, cols.size] = line }
          end
        end

        def blend(i, row, rows, col, cols, v, part)
          ph, pw = @sizes[i]
          p = @planes[i]
          (row...[row + rows, ph].min).each do |r|
            (col...[col + cols, pw].min).each do |c|
              at = r * pw + c
              p[at] = ((p[at] * (0x1010101 - part) + v * part) & U32) >> 24
            end
          end
        end

        # ff_blend_rectangle.
        def rectangle(argb, x0, y0, w, h)
          a = argb >> 24
          w, x0 = w + x0, 0 if x0 < 0
          h, y0 = h + y0, 0 if y0 < 0
          w, h = [w, @w - x0].min, [h, @h - y0].min
          return if w <= 0 || h <= 0 || a == 0

          values = Moving.draw_colour(@comps, [argb >> 16 & 255, argb >> 8 & 255, argb & 255, a])
          alpha = 0x10203 * a + 2
          @comps.chars.each_with_index do |c, i|
            next if c == "a" || i >= @planes.size

            sw, sh = @sub[i]
            left, wide, right = Moving.bounds(sw, x0, w)
            top, high, bottom = Moving.bounds(sh, y0, h)
            along = []
            along << [(left * alpha) >> sw, 1] if left != 0
            along << [alpha, wide] if wide != 0
            along << [(right * alpha) >> sw, 1] if right != 0
            rows = []
            rows << [1, true] if top != 0
            rows << [high, false] if high != 0
            rows << [1, true] if bottom != 0
            row = y0 >> sh
            rows.each do |count, half|
              col = x0 >> sw
              along.each_with_index do |(part, n), k|
                if half # a row that is only partly in: half of the alpha, then the part of the block
                  whole = !(left != 0 && k == 0 || right != 0 && k == along.size - 1)
                  part = whole ? alpha >> 1 : ((left != 0 && k == 0 ? left : right) * (alpha >> 1)) >> sw
                end
                blend(i, row, count, col, n, values[i], part)
                col += n
              end
              row += count
            end
          end
        end

        # ff_blend_mask; mask: rows of the alpha of each pixel, 0 to 255.
        def mask(argb, mask, x0, y0)
          a = argb >> 24
          mh, mw = mask.size, mask[0].size
          if x0 < 0
            mask = mask.map { |r| r[-x0..] || [] }
            mw, x0 = mw + x0, 0
          end
          if y0 < 0
            mask = mask[-y0..] || []
            mh, y0 = mh + y0, 0
          end
          mw, mh = [mw, @w - x0].min, [mh, @h - y0].min
          return if mw <= 0 || mh <= 0 || a == 0

          mask = mask[0, mh].map { |r| r[0, mw] }
          values = Moving.draw_colour(@comps, [argb >> 16 & 255, argb >> 8 & 255, argb & 255, a])
          alpha = (0x10307 * a + 3) >> 8
          starts = lambda do |sub, at, n|
            first, whole, last = Moving.bounds(sub, at, n)
            got = first != 0 ? [0] : []
            got += (0...whole).map { |i| first + (i << sub) }
            got << first + (whole << sub) if last != 0
            got
          end
          @comps.chars.each_with_index do |c, i|
            next if c == "a" || i >= @planes.size

            sw, sh = @sub[i]
            xs, ys = starts.(sw, x0, mw), starts.(sh, y0, mh)
            ph, pw = @sizes[i]
            p = @planes[i]
            row, col = y0 >> sh, x0 >> sw
            ys.each_with_index do |from_y, j|
              to_y = ys[j + 1] || mh
              xs.each_with_index do |from_x, k|
                to_x = xs[k + 1] || mw
                total = 0
                (from_y...to_y).each { |y| (from_x...to_x).each { |x| total += mask[y][x] } }
                part = (total >> (sw + sh)) * alpha
                at = (row + j) * pw + col + k
                p[at] = ((p[at] * (0x1010101 - part) + values[i] * part) & U32) >> 24 if row + j < ph && col + k < pw
              end
            end
          end
        end
      end

      # color_gradient.
      def gradient(index)
        low = index & 255
        high = 255 - (index & 255)
        [0xFF0000 + (low << 8), 0x00FF00 + (high << 16), 0x00FF00 + low, 0x0000FF + (high << 8), 0x0000FF + (low << 16),
         0xFF0000 + high][index >> 8]
      end

      def testsrc2(o, comps, sub, w, h)
        step = 1 / Sources.rate(o)
        opacity = Sources.int(o, "alpha", 255, 0, 255) << 24
        hmax = sub.map { |s| s[0] }.max
        vmax = sub.map { |s| s[1] }.max
        # ff_draw_round_to_sub.
        to_sub = lambda do |shift, way, v|
          next v if shift == 0

          v += way != 0 ? (1 << shift) - 1 : 1 << (shift - 1) if way >= 0
          (v >> shift) << shift
        end
        tx = ->(way, v) { to_sub.(hmax, way, v) }
        ty = ->(way, v) { to_sub.(vmax, way, v) }
        # av_rescale_q of the frame's number, from the time base into p / q.
        turned = ->(n, p, q) { rescale(n, step.numerator * q, step.denominator * p) }
        # the random alpha of the checker: the i-th step of r = r * 1664525 + 1013904223 is mul[i] * r + add[i]
        mul = []
        add = []
        m = 1
        c = 0
        256.times do
          m = (m * 1664525) & U32
          c = (c * 1664525 + 1013904223) & U32
          mul << m
          add << c
        end

        lambda do
          frames do |out|
            n = 0
            loop do
              f = Canvas.new(comps, sub, w, h)
              x = 0
              (1...7).each do |i|
                x2 = tx.(0, rescale(i, w, 6))
                f.fill((i & 1 != 0 ? 0xFF0000 : 0) | (i & 2 != 0 ? 0x00FF00 : 0) | (i & 4 != 0 ? 0x0000FF : 0) | opacity,
                       x, 0, x2 - x, h)
                x = x2
              end
              if h >= 64 # the oblique gradient
                dx = tx.(1, 1)
                y0, g0 = turned.(n, 2, h - 16), turned.(n, 1, 128)
                0.step(w - 1, dx) do |xx|
                  g = (rescale(xx, 6 * 256, w) + g0) % (6 * 256)
                  y = (y0 + rescale(xx, h.div(2), w)) % (2 * (h - 16))
                  y = 2 * (h - 16) - y if y > h - 16
                  f.fill(gradient(g) | opacity, xx, ty.(0, y), dx, 16)
                end
              end
              if w >= 64 && h >= 64 # the hands of a clock
                size = ([w, h].min - 32) >> 1
                steps, xc, yc, cycle = [4, size >> 5].max, (w >> 2) + (w >> 1), h >> 2, size << 2
                3.times do |k|
                  pos = turned.(n, 64 >> (k << 1), cycle) % cycle
                  xh = pos < size ? pos : pos < 2 * size ? size : pos < 3 * size ? 3 * size - pos : 0
                  yh = pos < size ? 0 : pos < 2 * size ? pos - size : pos < 3 * size ? size : cycle - pos
                  xh, yh = xh - (size >> 1), yh - (size >> 1)
                  (1..steps).each do |i|
                    f.fill((0xBBBBBB ^ (0xFF << (k << 3))) & 0xffffff | opacity, tx.(-1, rescale(xh, i, steps) + xc),
                           ty.(-1, rescale(yh, i, steps) + yc), 8, 8)
                  end
                end
                # the beating rectangles
                size_l = ([w, h].min - 16) >> 2
                cycle, xc, yc = size_l << 3, w >> 2, (h >> 2) + (h >> 1)
                xm1, xm2, ym1, ym2 = tx.(-1, xc - 8), tx.(1, xc + 8), ty.(-1, yc - 8), ty.(1, yc + 8)
                size = turned.(n, 4, cycle)
                phase, size = size.div(size_l), size % size_l
                size = size_l - size if phase & 1 != 0
                phase = (phase >> 1) & 3
                x1, x2, y1, y2 = tx.(-1, xc - 4 - size), tx.(1, xc + 4 + size), ty.(-1, yc - 4 - size), ty.(1, yc + 4 + size)
                grey = 0xFF808080
                f.fill(grey, x1, ym1, x2 - x1, ym2 - ym1) if phase == 0 || phase == 2
                f.fill(grey, xm1, y1, xm2 - xm1, y2 - y1) if phase == 1 || phase == 2
                f.fill(grey, x1, y1, x2 - x1, y2 - y1) if phase == 3
              end
              # the checker of noise
              r = n & U32
              rescale(5, h, 8).step(rescale(7, h, 8) - 16, 16) do |y|
                rescale(5, w, 8).step(rescale(7, w, 8) - 16, 16) do |xx|
                  next if (xx ^ y) & 16 != 0

                  values = mul.zip(add).map { |a, b| (a * r + b) & U32 }
                  r = values[-1]
                  f.mask(0xFF00FF80, values.map { |v| v >> 24 }.each_slice(16).to_a, xx, y)
                end
              end
              if w >= 16 && h >= 16 # the bouncing square
                bw, bh = w - 8, h - 8
                xx, y = turned.(n, 233, 55 * bw) % (bw << 1), turned.(n, 233, 89 * bh) % (bh << 1)
                xx = (bw << 1) - xx if xx > bw
                y = (bh << 1) - y if y > bh
                f.fill(0xFF8000FF, tx.(-1, xx), ty.(-1, y), 8, 8)
              end
              # the time and the number
              time = turned.(n, 1, 1000) % 86_400_000
              f.rectangle(0xC0000000, 2, 2, 100, 36)
              text = format("%02d:%02d:%02d.%03d\n%12d", time.div(3_600_000), time.div(60_000) % 60, time.div(1000) % 60, time % 1000, n)
              text.split("\n").each_with_index do |chars, line|
                chars.chars.each_with_index do |ch, k|
                  glyph = FONT.fetch(ch).map { |byte| 7.downto(0).map { |bit| (byte >> bit & 1) * 255 } }
                  f.mask(0xFFFF8000, glyph, 4 + 8 * k, 4 + 16 * line)
                end
              end
              out << f.planes.map { |p| pack(p) }
              n += 1
            end
          end
        end
      end

      # --- allrgb, allyuv

      def all(name)
        lambda do
          if name == "allrgb"
            across = (0...4096).map { |x| x & 255 }.pack("C*")
            first = across * 4096
            second = (0...4096).map { |y| [y & 255].pack("C") * 4096 }.join
            third = (0...4096).map do |y|
              hi = (y >> 8) << 4
              (0...4096).map { |x| (x >> 8) | hi }.pack("C*")
            end.join
          else
            luma = ((0...2048).map { |i| i.div(8) } + 2047.downto(0).map { |i| i.div(8) }).map { |v| v & 255 }.pack("C*")
            first = luma * 4096
            rows = (0...16).map do |y|
              row = Array.new(4096, 0)
              (0...2048).each do |i|
                u = y + (i % 8) * 16
                row[i] = u & 255
                row[4095 - i] = (128 + u) & 255
              end
              row.pack("C*")
            end
            second = rows.join * 256
            third = (0...4096).map { |y| [(256 * y).div(4096) & 255].pack("C") * 4096 }.join
          end
          made = [first.b, second.b, third.b] # allyuv writes its three planes as they come, also of gbrp
          frames { |out| loop { out << made.map(&:dup) } }
        end
      end

      # --- cellauto, life, sierpinski

      def cellauto(o)
        rule = Sources.int(o, "rule", 110, 0, 255)
        ratio = number(o, "random_fill_ratio", 1 / 1.61803398874989484820, 0, 1)
        scroll, full, stitch = %w[scroll start_full stitch].map { |k| T.switch(o.fetch(k, "1")) }
        pattern = o["pattern"]
        raise Error, "a pattern from a file" if o.key?("filename")

        row = nil
        if !pattern.nil?
          row = pattern.split("\n", -1)[0].to_s
          if o.key?("size")
            w, h = FFmpeg.parse_size(o["size"])
            raise Error, "a pattern wider than the picture" if pattern.size > w
          else
            w = pattern.size
            h = (w * 1.61803398874989484820).to_i
          end
        else
          w, h = FFmpeg.parse_size(o.fetch("size", "320x518"))
        end
        raise Error, "a source of #{w}x#{h} pixels" if w == 0 || h == 0 || w * h > MOST

        first = Array.new(w, 0)
        if !pattern.nil?
          at = (w - pattern.size).div(2)
          row.chars.each_with_index { |c, i| first[at + i] = c.ord >= 33 && c.ord <= 126 ? 1 : 0 }
        else
          lfg = Lfg.new(seed(o))
          first = Array.new(w) { lfg.get.to_f / U32 <= ratio ? 1 : 0 }
        end
        table = (0...8).map { |v| rule >> v & 1 }

        draw = lambda do
          frames do |out|
            rows = Array.new(h) { [0] * w }
            rows[0] = first.dup
            at = generation = 0
            evolve = lambda do
              prev = rows[at]
              got = Array.new(w) do |x|
                l = x == 0 ? (stitch ? prev[w - 1] : 0) : prev[x - 1]
                r = x == w - 1 ? (stitch ? prev[0] : 0) : prev[x + 1]
                table[l << 2 | prev[x] << 1 | r]
              end
              at = (at + 1) % h
              rows[at] = got
              generation += 1
            end
            (h - 1).times { evolve.() } if full
            loop do
              top = scroll && generation >= h ? (at + 1) % h : 0
              out << [rows.rotate(top).map { |r| r.map { |v| v * 255 }.pack("C*") }.join]
              evolve.()
            end
          end
        end
        [[w, h], draw]
      end

      def life(o, fmt)
        raise Error, "a grid from a file" if o.key?("filename")

        w, h = FFmpeg.parse_size(o.fetch("size", "320x240"))
        raise Error, "a source of #{w}x#{h} pixels" if w * h > MOST

        text = o.fetch("rule", "B3/S23")
        born = stay = 0
        if !text.empty? && "bBsS".include?(text[0])
          parts = text.split("/", -1)
          ok = parts.all? do |part|
            !part.empty? && "bBsS".include?(part[0]) && part[1..].chars.all? { |c| "012345678".include?(c) } &&
              part[1..].chars.uniq.size == part.size - 1
          end
          raise Error, "the rule #{text}" unless ok && parts.map { |p| p[0, 1].downcase }.uniq.size == parts.size

          parts.each do |part|
            bits = part[1..].chars.sum { |c| 1 << c.to_i }
            "bB".include?(part[0]) ? born = bits : stay = bits
          end
        elsif /\A\d+\z/.match?(text)
          born, stay = text.to_i & 511, text.to_i >> 9 & 0xffff
        else
          raise Error, "the rule #{text}"
        end
        ratio = number(o, "random_fill_ratio", 1 / 1.61803398874989484820, 0, 1)
        stitch = T.switch(o.fetch("stitch", "1"))
        mold = Sources.int(o, "mold", 0, 0, 255)
        alive_c, dead_c, mold_c = [%w[life_color white], %w[death_color black], %w[mold_color black]]
                                  .map { |k, d| T.colour(o.fetch(k, d))[0, 3] }
        coloured = mold != 0 || alive_c.any? { |v| v != 255 } || dead_c.any? { |v| v != 0 }
        if (fmt == "rgb24") != coloured
          raise Error, "life draws gray frames (format=gray), or rgb24 ones with mold or colours (format=rgb24)"
        end

        lfg = Lfg.new(seed(o))
        first = Array.new(w * h) { lfg.get.to_f / U32 <= ratio ? 255 : 0 }

        draw = lambda do
          frames do |out|
            grid = first
            loop do
              if !coloured
                out << [grid.map { |v| v == 255 ? 255 : 0 }.pack("C*")]
              else
                planes = (0...3).map do |k|
                  grid.map do |v|
                    next alive_c[k] if v == 255
                    next dead_c[k] if mold == 0

                    age = [(255 - v) * mold, 255].min
                    ((dead_c[k] * 256 + (mold_c[k] - dead_c[k]) * age + 128) * 257) >> 16
                  end.pack("C*")
                end
                out << planes
              end
              live = grid.map { |v| v == 255 ? 1 : 0 }
              grid = grid.each_with_index.map do |v, i|
                y, x = i.divmod(w)
                count = 0
                (-1..1).each do |dy|
                  (-1..1).each do |dx|
                    next if dx == 0 && dy == 0

                    yy, xx = y + dy, x + dx
                    if stitch
                      count += live[(yy % h) * w + xx % w]
                    elsif yy >= 0 && yy < h && xx >= 0 && xx < w
                      count += live[yy * w + xx]
                    end
                  end
                end
                ((v == 255 ? stay : born) >> count) & 1 == 1 ? 255 : [v - 1, 0].max
              end
            end
          end
        end
        [[w, h], draw]
      end

      def sierpinski(o, w, h)
        start = seed(o, "seed")
        jump = Sources.int(o, "jump", 100, 1, 10_000)
        kind = { "carpet" => 0, "0" => 0, "triangle" => 1, "1" => 1 }[o.fetch("type", "0")]
        raise Error, "type=#{o['type']}" if kind.nil?

        lambda do
          frames do |out|
            lfg = Lfg.new(start)
            x = y = tx = ty = 0
            loop do
              if x == tx && y == ty
                r = lfg.get
                mod = 2 * jump + 1
                tx += (r & 0xffff) % mod - jump
                ty += (r >> 16) % mod - jump
              else
                x += (x < tx ? 1 : 0) - (x > tx ? 1 : 0)
                y += (y < ty ? 1 : 0) - (y > ty ? 1 : 0)
              end
              plane = Array.new(w * h, 255)
              h.times do |j|
                py = y + j
                w.times do |i|
                  px = x + i
                  black = false
                  if kind != 0
                    black = (px & py) != 0
                  else
                    a, b = px.abs, py.abs
                    while a != 0 && b != 0
                      if a % 3 == 1 && b % 3 == 1
                        black = true
                        break
                      end
                      a /= 3
                      b /= 3
                    end
                  end
                  plane[j * w + i] = 0 if black
                end
              end
              a = plane.pack("C*")
              out << [a, a.dup, a.dup]
            end
          end
        end
      end

      # --- gradients

      class Libm
        def initialize
          lib = Fiddle.dlopen("libm.so.6")
          make = ->(n, args) { Fiddle::Function.new(lib[n], [Fiddle::TYPE_FLOAT] * args, Fiddle::TYPE_FLOAT) }
          @sinf, @cosf = make.("sinf", 1), make.("cosf", 1)
          @atan2f, @fmodf = make.("atan2f", 2), make.("fmodf", 2)
        end

        def sinf(x) = @sinf.call(x)
        def cosf(x) = @cosf.call(x)
        def atan2f(a, b) = @atan2f.call(a, b)
        def fmodf(a, b) = @fmodf.call(a, b)
      end

      def gradients(o, w, h)
        n = Sources.int(o, "nb_colors", 2, 2, 8)
        kind = { "linear" => 0, "radial" => 1, "circular" => 2, "spiral" => 3 }[o.fetch("type", "0")]
        kind ||= Sources.int(o, "type", 0, 0, 3)
        raise Error, "random colours: give c0 to c#{n - 1}" if (0...n).any? { |i| o.fetch("c#{i}", "random") == "random" }

        colours = (0...8).map { |i| i < n ? T.colour(o.fetch("c#{i}")) : [0, 0, 0, 0] }
        at = %w[x0 y0 x1 y1].map { |k| Sources.int(o, k, -1, -1) }
        sizes = [w, h, w, h]
        if at.zip(sizes).any? { |v, m| !(v >= 0 && v < m) }
          lfg = Lfg.new(seed(o, "seed"))
          at = at.zip(sizes).map { |v, m| v >= 0 && v < m ? v : lfg.get % m }
        end
        speed = Vision.f32(number(o, "speed", 0.01, 0.00001, 1))
        libm = Libm.new
        f = ->(v) { Vision.f32(v) }

        lambda do
          frames do |out|
            pts = 0
            loop do
              angle = f.(libm.fmodf(f.(f.(pts) * speed), f.(2.0 * Math::PI)))
              w2, h2 = f.(w / 2.0), f.(h / 2.0)
              c, s = f.(libm.cosf(angle)), f.(libm.sinf(angle))
              x0, y0, x1, y1 = at.map { |v| f.(v) }
              turn_x = ->(x, y) { f.(f.(f.(f.(x - w2) * c) - f.(f.(y - h2) * s)) + w2) }
              turn_y = ->(x, y) { f.(f.(f.(f.(x - w2) * s) + f.(f.(y - h2) * c)) + h2) }
              fx0, fy0 = turn_x.(x0, y0), turn_y.(x0, y0)
              fx1, fy1 = turn_x.(x1, y1), turn_y.(x1, y1)
              odx, ody = f.(fx1 - fx0), f.(fy1 - fy0)
              planes = Array.new(4) { Array.new(w * h, 0) }
              h.times do |py|
                w.times do |px|
                  opx, opy = f.(px - fx0), f.(py - fy0)
                  case kind
                  when 0
                    length = f.(f.(odx * odx) + f.(ody * ody))
                    along = f.(f.(opx * odx) + f.(opy * ody))
                  when 1
                    length = f.(Math.sqrt(f.(f.(odx * odx) + f.(ody * ody))))
                    along = f.(Math.sqrt(f.(f.(opx * opx) + f.(opy * opy))))
                  else
                    length = f.(Math::PI * 2.0)
                    turn = libm.atan2f(opx, opy) + Math::PI
                    if kind == 3
                      turn += f.(px / (fx1 > fx0 ? fx1 : fx0))
                      turn = libm.fmodf(f.(turn), f.(2.0 * Math::PI))
                    end
                    along = f.(turn)
                  end
                  factor = length == 0 ? (along > 0 ? 1.0 : 0.0) : f.(along / length)
                  factor = factor > 0 ? (factor < 1 ? factor : 1.0) : 0.0
                  scaled = f.(factor * f.(n + (kind >= 2 ? 1 : 0) - 1))
                  i = scaled.floor
                  j = i + 1
                  i, j = n - 1, 0 if i >= n - 1
                  x = f.(scaled - f.(i))
                  y = f.(1.0 - x)
                  colour = if factor <= 0 then colours[0]
                           elsif factor >= 1 then colours[n - 1]
                           else (0...4).map { |k| f.(f.(colours[i][k] * y) + f.(colours[j][k] * x)).round(half: :even) }
                           end
                  4.times { |k| planes[k][py * w + px] = colour[k] }
                end
              end
              out << planes.map { |p| pack(p) }
              pts += 1
            end
          end
        end
      end

      # --- mptestsrc

      MPTESTS = %w[dc_luma dc_chroma freq_luma freq_chroma amp_luma amp_chroma cbp mv ring1 ring2 all].freeze
      COS = (0...8).map { |i| (0...8).map { |j| (i == 0 ? Math.sqrt(0.125) : 0.5) * Math.cos((Math::PI / 8.0) * i * (j + 0.5)) } }.freeze

      # src: an 8x8 block of integers as 64; the sums in the order of the C loops, one term after the other.
      def idct(src)
        tmp = (0...64).map do |at|
          i, j = at.divmod(8)
          (0...8).reduce(0.0) { |s, k| s + COS[k][j] * src[i * 8 + k] }
        end
        (0...64).map do |at|
          i, j = at.divmod(8)
          v = (0...8).reduce(0.0) { |s, k| s + COS[k][i] * tmp[k * 8 + j] }
          v.round(half: :even).clamp(0, 255)
        end
      end

      def mptestsrc(o)
        text = o.fetch("test", "all")
        test = MPTESTS.index(text) || Sources.int(o, "test", 10, 0, 10)
        most = Sources.int(o, "max_frames", 30, 1)
        cache = {}

        lambda do
          frames do |out|
            n = 0
            loop do
              luma = Array.new(512 * 512, 0)
              u = Array.new(256 * 256, 128)
              v = Array.new(256 * 256, 128)
              frame, mod = n.div(most), n % most
              tt = test
              tt = frame % 10 if tt == 10 && mod != 0
              put = lambda do |plane, width, x, y, bw, bh, value|
                line = [value] * bw
                (y...y + bh).each { |r| plane[r * width + x, bw] = line }
              end
              # places: [x, y, amp, freq, dc] of blocks
              basis = lambda do |plane, width, places|
                places.each do |x, y, amp, freq, dc|
                  block = cache[[amp, freq, dc]] ||= begin
                    src = Array.new(64, 0)
                    src[0] = dc
                    src[freq] = amp if amp != 0
                    idct(src)
                  end
                  8.times { |r| plane[(y + r) * width + x, 8] = block[r * 8, 8] }
                end
              end
              case tt
              when 0, 1
                plane, width, color = tt == 0 ? [luma, 512, mod] : [u, 256, mod]
                0.step(255, 16) do |y|
                  0.step(255, 16) do |x|
                    put.(plane, width, x, y, 8, 8, color & 255)
                    color += 1
                  end
                end
              when 2, 3
                basis.(tt == 2 ? luma : u, tt == 2 ? 512 : 256, (0...64).map { |f| [16 * (f % 8), 16 * f.div(8), 4 * (96 + mod), f, 1024] })
              when 4, 5
                basis.(tt == 4 ? luma : u, tt == 4 ? 512 : 256, (0...256).map { |k| [16 * (k % 16), 16 * k.div(16), 4 * (mod + k), 1, 1024] })
              when 6
                places = [[], [], []]
                64.times do |cbp|
                  x, y = 16 * (cbp % 8), 16 * cbp.div(8)
                  [[0, 2 * x, 2 * y], [0, 2 * x + 8, 2 * y], [0, 2 * x, 2 * y + 8], [0, 2 * x + 8, 2 * y + 8], [1, x, y], [2, x, y]]
                    .each_with_index do |(p, dx, dy), bit|
                    places[p] << [dx, dy, (64 + mod) * 4, 1, 1024] if cbp >> bit & 1 == 1
                  end
                end
                [[luma, 512], [u, 256], [v, 256]].each_with_index { |(plane, width), i| basis.(plane, width, places[i]) }
              when 7
                256.times do |y|
                  luma[y * 512, 256] = (0...256).map { |x| (x + (mod * 8).div(y.div(32) + 1)) & 255 } if y & 16 == 0
                end
              when 8
                color = 0
                mod.step(255, 16) do |y|
                  mod.step(255, 16) do |x|
                    put.(luma, 512, x, y, 16, 16, ((x + y) & 16 != 0 ? color : -color) & 255)
                    color += 1
                  end
                end
              when 9
                256.times do |y|
                  256.times do |x|
                    d = Math.hypot(x - 128, y - 128)
                    inside = d / 20 - (d / 20).to_i < mod / 30.0
                    luma[y * 512 + x] = inside ? 255 : x
                    luma[y * 512 + 256 + x] = inside ? 0 : x
                  end
                end
              end
              out << [pack(luma), pack(u), pack(v)]
              n += 1
            end
          end
        end
      end

      def read(name, args) = T.options(name, args, MOVING.fetch(name)[0])

      # --- mandelbrot (vsrc_mandelbrot.c), in double as it is: the points of the frame before are kept and drawn again, and
      # pixels whose neighbours agree are not computed

      OUTER = { "iteration_count" => 0, "normalized_iteration_count" => 1, "white" => 2, "outz" => 3 }.freeze
      INNER = { "black" => 0, "period" => 1, "convergence" => 2, "mincol" => 3 }.freeze

      def libm(name, type)
        (@libm ||= {})[name] ||= begin
          lib = Fiddle.dlopen("libm.so.6")
          Fiddle::Function.new(lib[name], [type], name == "lrintf" || name == "lrint" ? Fiddle::TYPE_LONG : type)
        end
      end

      def mandelbrot(o, w, h)
        maxiter = Sources.int(o, "maxiter", 7189, 16, 1 << 20) # below 16 ffmpeg reads memory it did not write
        start_x = number(o, "start_x", -0.743643887037158704752191506114774, -100, 100)
        start_y = number(o, "start_y", -0.131825904205311970493132056385139, -100, 100)
        start_scale = number(o, "start_scale", 3.0, 0, 3.4028234663852886e38) / h
        end_scale = number(o, "end_scale", 0.3, 0, 3.4028234663852886e38) / h
        end_pts = number(o, "end_pts", 400.0, 0, 9.2e18)
        bailout = number(o, "bailout", 10.0, 0, 3.4028234663852886e38)**2
        xf = number(o, "morphxf", 0.01, -3.4e38, 3.4e38)
        yf = number(o, "morphyf", 0.0123, -3.4e38, 3.4e38)
        amp = number(o, "morphamp", 0.0, -3.4e38, 3.4e38)
        outer, inner = [["outer", OUTER, 1], ["inner", INNER, 3]].map do |key, names, default|
          text = o.fetch(key, default.to_s)
          v = names[text] || (text.match?(/\A\d\z/) && names.value?(text.to_i) ? text.to_i : nil)
          raise Error, "#{key}=#{text}" if v.nil?

          v
        end
        raise Error, "a source of #{w}x#{h} pixels" if w * h > 1 << 20
        raise Error, "start_scale=0 or end_scale=0" unless start_scale > 0 && end_scale > 0 && end_pts > 0

        sinf = libm("sinf", Fiddle::TYPE_FLOAT)
        lrintf = libm("lrintf", Fiddle::TYPE_FLOAT)
        lrint = libm("lrint", Fiddle::TYPE_DOUBLE)
        room = w * h * 3
        lambda do
          Enumerator.new do |out|
            color = Array.new(w * h, 0)
            cache = [] # [x, y, colour], y ascending
            zyklus_r = Array.new(maxiter + 16, 0.0)
            zyklus_i = Array.new(maxiter + 16, 0.0)
            dither = 0
            (0..).each do |pts|
              scale = start_scale * (end_scale / start_scale)**(pts / end_pts)
              nxt = []
              # fill_from_cache: the cached points down to py, drawn into row y of color and/or kept for the next frame
              fill = lambda do |at, row, keep, py|
                return at unless amp == 0

                while at < cache.size
                  point = cache[at]
                  break if point[1] > py

                  at += 1
                  x = lrint.call((point[0] - start_x) / scale + w / 2)
                  next if x < 0 || x >= w

                  color[row * w + x] = point[2] if row
                  nxt << point if keep && nxt.size < room
                end
                at
              end
              in_at = fill.call(0, nil, false, start_y + scale * (-(h / 2) - 0.5))
              tmp_at = in_at
              color.fill(0, 0, w)
              h.times do |y|
                ci = start_y + scale * (y - h / 2)
                in_at = fill.call(in_at, nil, true, ci)
                if y + 1 < h
                  color.fill(0, w * (y + 1), w)
                  tmp_at = fill.call(tmp_at, y + 1, false, ci + 3 * scale / 2)
                end
                w.times do |x|
                  cr = start_x + scale * (x - w / 2)
                  zr = cr
                  zi = ci
                  c = 0
                  dv = dither / 4_294_967_296.0
                  dither = (dither * 1_664_525 + 1_013_904_223) & U32
                  here = x + y * w
                  next if color[here] & 0xff000000 != 0

                  if amp == 0
                    if interpol(color, x, y, w, h)
                      nxt << [cr, ci, color[here]] if nxt.size < room
                      next
                    end
                  else
                    zr += Math.cos(pts * xf) * amp
                    zi += Math.sin(pts * yf) * amp
                  end
                  cyclic = x == 0 || inner != 0 || color[here - 1] == 0xff000000
                  epsilon = cyclic ? Vision.f32(scale * ((x - w / 2).abs + (y - h / 2).abs) / w) : 0.0
                  i = 0
                  while i < maxiter - 8
                    k = 0
                    left = false
                    while k < 8
                      if k.odd?
                        t = zr
                        zr = t * t - zi * zi + cr
                        zi = 2 * t * zi + ci
                        nr = zr
                      else
                        nr = zr * zr - zi * zi + cr
                        zi = 2 * zr * zi + ci
                      end
                      if cyclic && k.odd? && (zyklus_r[i >> 1] - nr).abs + (zyklus_i[i >> 1] - zi).abs <= epsilon
                        left = true
                        break
                      end
                      zyklus_r[i] = nr
                      zyklus_i[i] = zi
                    zr = nr unless k.odd? # the odd steps go on from the real part that the even ones leave
                      k += 1
                      i += 1 if k < 8
                    end
                    break if left

                    if zr * zr + zi * zi > bailout
                      i -= 7 < i ? 7 : i
                      while i < maxiter
                        zr = zyklus_r[i]
                        zi = zyklus_i[i]
                        if zr * zr + zi * zi > bailout
                          case outer
                          when 0, 1
                            v = outer == 0 ? i.to_f : i + Math.log2(Math.log(bailout) / Math.log(zr * zr + zi * zi))
                            zr = v
                            a = lrintf.call(Vision.f32(Vision.f32(sinf.call(Vision.f32(v)) + 1) * 127))
                            b = lrintf.call(Vision.f32(Vision.f32(sinf.call(Vision.f32(v / 1.234)) + 1) * 127))
                            g = lrintf.call(Vision.f32(Vision.f32(sinf.call(Vision.f32(v / 100)) + 1) * 127))
                            c = (a + b * 65536 + g * 256) & U32
                          when 2 then c = 0xffffff
                          else
                            zr /= bailout
                            zi /= bailout
                            c = (((zr * 128 + 128).to_i & 0xff) * 256 + ((zi * 128 + 128).to_i & 0xff)) & U32
                          end
                          break
                        end
                        i += 1
                      end
                      break
                    end
                    i += 1
                  end
                  c = inside(inner, i, zr, zi, zyklus_r, zyklus_i, epsilon, dv, maxiter, lrintf) if c == 0
                  c |= 0xff000000
                  color[here] = c
                  nxt << [cr, ci, c] if nxt.size < room
                end
                in_at = fill.call(in_at, nil, true, ci + scale / 2)
              end
              cache = nxt
              out << [0, 8, 16].map { |s| color.map { |v| (v >> s) & 0xff }.pack("C*") }
            end
          end
        end
      end

      # A pixel of the set: what `inner` colours it with.
      def inside(inner, i, zr, zi, zyklus_r, zyklus_i, epsilon, dv, maxiter, lrintf)
        case inner
        when 1
          j = i - 1
          near = Vision.f32(Vision.f32(epsilon * epsilon) * 10)
          j -= 1 while j > 0 && !((zyklus_r[j] - zr)**2 + (zyklus_i[j] - zi)**2 < near)
          return 0 unless j > 0

          c = i - j
          (((c << 5) & 0xe0) + ((c << 10) & 0xe000) + ((c << 15) & 0xe00000)) & U32
        when 2 then ((i * 255.0 / maxiter + dv).floor * 0x010101) & U32
        when 3
          closest = 9999.0
          at = 0
          (i - 1).downto(0) do |j|
            d = zyklus_r[j] * zyklus_r[j] + zyklus_i[j] * zyklus_i[j]
            next unless d < closest

            closest = d
            at = j
          end
          closest = Math.sqrt(closest)
          (lrintf.call(Vision.f32((zyklus_r[at] / closest + 1) * 127 + dv)) +
           lrintf.call(Vision.f32((zyklus_i[at] / closest + 1) * 127 + dv)) * 256) & U32
        else 0
        end
      end

      # The pixel as the mean of neighbours that agree -> whether it was set
      def interpol(color, x, y, w, h)
        return false if x == 0 || y == 0 || x + 1 == w || y + 1 == h
        return false if [(x - (w >> 1)).abs * h, (y - (h >> 1)).abs * w].max < (w * h >> 3)

        at = x + y * w
        a, b, c, d = color[at + 1], color[at + w - 1], color[at + w], color[at + w + 1]
        if a != 0 && c != 0
          b, d = color[at - 1], color[at - w]
        elsif b != 0 && d != 0
          a, c = color[at - w + 1], color[at - w - 1]
        elsif c != 0
          d, a, b = color[at - w], color[at - 1], color[at - w + 1]
        elsif d != 0
          c, a, b = color[at - w - 1], color[at - 1], color[at - w + 1]
        else
          return false
        end
        mean = 0xff000000
        [0, 8, 16].each do |s|
          ac, bc, cc, dc = (a >> s) & 0xff, (b >> s) & 0xff, (c >> s) & 0xff, (d >> s) & 0xff
          return false if (ac + bc - cc - dc).abs > 5 || (ac - bc).abs + (cc - dc).abs > 20

          mean |= (ac + bc + cc + dc + 2) / 4 << s
        end
        color[at] = mean
        true
      end

      def picture(name, args, fmt, layout)
        o = read(name, args)
        Sources.rate(o)
        raise Error, "a sample aspect ratio" unless %w[1 1/1 1:1].include?(o.fetch("sar", "1"))

        sub, comps = layout[0], layout[1]
        full = matrix = nil
        if name == "cellauto" || name == "life"
          size, draw = name == "cellauto" ? cellauto(o) : life(o, fmt)
          return [size, full, matrix, nil, draw]
        end
        w, h = case name
               when "allrgb", "allyuv" then [4096, 4096]
               when "mptestsrc" then [512, 512]
               else FFmpeg.parse_size(o.fetch("size", %w[sierpinski gradients mandelbrot].include?(name) ? "640x480" : "320x240"))
               end
        if name == "testsrc2"
          sw = sub.map { |s| s[0] }.max
          sh = sub.map { |s| s[1] }.max
          w, h = w >> sw << sw, h >> sh << sh
        end
        raise Error, "a source of #{w}x#{h} pixels" if w * h > MOST
        raise Error, "an empty picture" if w == 0 || h == 0

        draw = case name
               when "testsrc" then testsrc(o, w, h)
               when "testsrc2" then testsrc2(o, comps, sub, w, h)
               when "allrgb", "allyuv" then all(name)
               when "sierpinski" then sierpinski(o, w, h)
               when "gradients" then gradients(o, w, h)
               when "mandelbrot" then mandelbrot(o, w, h)
               else mptestsrc(o)
               end
        [[w, h], full, matrix, Sources.seconds(o), draw]
      end
    end

    module FFmpeg
      module_function

      # For each source of the model that moves, in the order of its inputs (they are behind those of the videos): an endless
      # Enumerator of its frames from frame 0 on, each a list of the bytes of the planes as the model reads them.
      def drawn(model)
        said = JSON.parse(model.meta.fetch("drawn", "[]"))
        said.map do |name, args, fmt|
          draw = Moving.picture(name, args, fmt, FORMATS.fetch(fmt))[4]
          frames = draw.call
          next frames unless PACKED.include?(fmt)

          Enumerator.new do |out|
            loop do
              planes = frames.next
              out << [planes.map(&:bytes).transpose.flatten.pack("C*")]
            end
          end
        end
      end
    end
  end
end
