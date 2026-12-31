# frozen_string_literal: true
# ffmpeg's datascope and pixscope (scripts/vision_filters_scope.py and their options in vision_ffmpeg_counts.py).
require_relative "options"

module UopGen
  module Vision
    module Scope
      # The glyphs of 0 to 9 and A to F of libavutil's avpriv_cga_font
      FONT = %w[7cc6cedef6e67c00 307030303030fc00 78cc0c3860ccfc00 78cc0c380ccc7800 1c3c6cccfe0c1e00 fcc0f80c0ccc7800
                3860c0f8cccc7800 fccc0c1830303000 78cccc78cccc7800 78cccc7c0c187000 3078ccccfccccc00 fc66667c6666fc00
                3c66c0c0c0663c00 f86c6666666cf800 fe6268786862fe00 fe6268786860f000].freeze
      bits = ->(hex) { [hex].pack("H*").bytes.map { |b| (0...8).map { |x| (b >> (7 - x)) & 1 } } }
      GLYPHS = FONT.map { |g| bits.(g) }.freeze
      ALPHA = (0x10307 * 255 + 3) >> 8
      LETTERS = { "C" => "3c66c0c0c0663c00", "H" => "ccccccfccccccc00", "A" => "3078ccccfccccc00", "V" => "cccccccccc783000",
                  "G" => "3c66c0c0ce663e00", "M" => "c6eefefed6c6c600", "I" => "7830303030307800", "N" => "c6e6f6decec6c600",
                  "X" => "c6c66c38386cc600", "R" => "fc66667c6c66e600", "S" => "78cce0701ccc7800", "T" => "fcb4303030307800",
                  "D" => "f86c6666666cf800", "Y" => "cccccc7830307800", "U" => "ccccccccccccfc00", "B" => "fc66667c6666fc00" }.freeze
      CODES = [" ", ".", *"0".."9", *LETTERS.keys].each_with_index.to_h.freeze
      SCOPE_GLYPHS = [Array.new(8) { [0] * 8 }, *["0000000000303000", *FONT[0, 10], *LETTERS.values].map { |g| bits.(g) }].freeze

      module_function

      # blend_pixel of drawutils.c, in 64 bits that wrap
      def blend(dst, src, mask)
        a = mask * ALPHA
        (((0x1010101 - a) * dst + a * src) & 0xffffffff) >> 24
      end

      def shift_up(v, s) = -(-v >> s)

      def text(canvas, str, x, y, colour, vertical, sh, sw)
        plane, fh, fw = canvas
        str.each_char do |ch|
          glyph = GLYPHS[ch.to_i(16)]
          mask = Array.new(8 + (1 << sh)) { [0] * (8 + (1 << sw)) }
          oy = y & ~((1 << sh) - 1)
          ox = x & ~((1 << sw) - 1)
          8.times { |i| 8.times { |j| mask[y - oy + i][x - ox + j] = glyph[i][j] * 255 } }
          mask.each_with_index { |r, i| r.each_index { |j| r[j] = 0 if i >= [fh - oy, 0].max || j >= [fw - ox, 0].max } }
          h = shift_up(mask.size, sh)
          w = shift_up(mask[0].size, sw)
          y0 = oy >> sh
          x0 = ox >> sw
          [h, plane.size - y0].min.times do |i|
            [w, plane[0].size - x0].min.times do |j|
              total = 0
              (1 << sh).times do |a|
                (1 << sw).times { |b| total += mask.dig((i << sh) + a, (j << sw) + b) || 0 }
              end
              plane[y0 + i][x0 + j] = blend(plane[y0 + i][x0 + j], colour, total >> (sh + sw))
            end
          end
          vertical ? y += 8 : x += 8
        end
      end

      def datascope(g, planes, a)
        w, h, mode, dec = a.values_at("w", "h", "mode", "dec")
        shift_h, shift_w, black = a.values_at("shift_h", "shift_w", "black")
        comps = a["comps"]
        ncomp = comps.count("^x")
        alpha = comps.index("a") || -1
        shown = (0...ncomp).select { |p| (a["components"] >> p) & 1 == 1 }
        pp = [shown.size, 1].max
        chars = 2 + dec
        digits = dec != 0 ? 3 : 2
        in_h = planes[0].h
        in_w = planes[0].w
        xoff = yoff = 0
        if a["axis"] != 0
          yoff = (a["x"] + w / (chars * 10)).to_s.size * 10
          xoff = (a["y"] + h / (pp * 12)).to_s.size * 10
          raise Error, "datascope: the picture is too small for the numbers of its axes" if h < yoff || w < xoff
        end
        cw = chars * 10
        ch = pp * 12
        across = [[w > xoff ? (w - xoff) / cw : 0, in_w - a["x"]].min, 0].max
        down = [[h > yoff ? (h - yoff) / ch : 0, in_h - a["y"]].min, 0].max

        # What is the same for every frame: the background, and the axes
        still = (0...planes.size).map do |q|
          sh = shift_h[q]
          sw = shift_w[q]
          plane = Array.new(shift_up(h, sh)) { [black[q]] * shift_up(w, sw) }
          if a["axis"] != 0
            canvas = [plane, h, w]
            y_count = (h - yoff) / ch
            x_count = (w - xoff) / cw
            fill = lambda do |x, y, fw, fh|
              ((y >> sh)...[(y >> sh) + shift_up(fh, sh), plane.size].min).each do |i|
                ((x >> sw)...[(x >> sw) + shift_up(fw, sw), plane[0].size].min).each { |j| plane[i][j] = a["gray"][q] }
              end
            end
            write = lambda do |s, x, y, vertical|
              text(canvas, s, x, y, a["yellow"][q], vertical, sh, sw) if q != alpha && comps[q] != "x"
            end
            y_count.times do |y|
              fill.(0, yoff + y * ch + (pp + 1) * pp - 2, xoff, 10)
              write.((a["y"] + y).to_s, 2, yoff + y * ch + (pp + 1) * pp, false)
            end
            x_count.times do |x|
              fill.(xoff + x * cw + 2 * chars - 2, 0, 10, yoff)
              write.((a["x"] + x).to_s, xoff + x * cw + 2 * chars, 2, true)
            end
          end
          plane
        end

        fixed = lambda do |q|
          flat = still[q]
          return g.flat(flat.size, flat[0].size, flat[0][0]) if flat.all? { |r| r.all?(flat[0][0]) }

          rows = flat.uniq.sort
          place = rows.each_with_index.to_h
          fh = flat.size
          fw = flat[0].size
          at = g.add(g.rows(flat.map { |r| place[r] * fw }, fw), g.cols((0...fw).to_a, fh))
          g.table(rows.flatten, at)
        end

        return (0...planes.size).map { |q| fixed.(q) } if across == 0 || down == 0

        (0...planes.size).map do |q|
          sh = shift_h[q]
          sw = shift_w[q]
          qh = still[q].size
          qw = still[q][0].size
          ys = (0...qh).map { |i| (i << sh) - yoff }
          xs = (0...qw).map { |i| (i << sw) - xoff }
          in_row = ys.map { |y| y >= 0 && y < down * ch }
          in_col = xs.map { |x| x >= 0 && x < across * cw }
          row = ys.each_with_index.map { |y, i| in_row[i] ? y / ch : 0 }
          col = xs.each_with_index.map { |x, i| in_col[i] ? x / cw : 0 }
          dy = ys.map { |y| y % ch - 2 }
          dx = xs.map { |x| x % cw - 2 }
          line = dy.map { |d| d >= 0 && d < 10 * pp ? d / 10 : -1 }
          gy = dy.each_with_index.map { |d, i| line[i] >= 0 ? d % 10 : 0 }
          gx = dx.map { |d| d % 8 }
          nth = dx.map { |d| d >= 0 && d < 8 * chars ? d / 8 : -1 }
          glyph_row = (0...qh).map { |i| in_row[i] && line[i] >= 0 && line[i] < shown.size && gy[i] < 8 }
          glyph_col = (0...qw).map { |i| in_col[i] && nth[i] >= 0 && nth[i] < digits }

          value = lambda do |p|
            pys = row.map { |r| [(a["y"] + r) >> shift_h[p], planes[p].h - 1].min }
            pxs = col.map { |c| [(a["x"] + c) >> shift_w[p], planes[p].w - 1].min }
            g.taken(planes[p], g.add(g.rows(pys.map { |y| y * planes[p].w }, qw), g.cols(pxs, qh)))
          end
          product = lambda do |r, c|
            g.mul(g.rows(r.map { |v| v ? 1 : 0 }, qw), g.cols(c.map { |v| v ? 1 : 0 }, qh))
          end

          cell = product.(in_row, in_col)
          color2 = mode == 2
          blended = q != alpha && comps[q] != "x" && !shown.empty?
          own = color2 || (mode == 1 && blended) ? value.(q) : nil
          v = fixed.(q)
          v = g.where("Greater", cell, 0, own, v) if color2
          if blended
            number = value.(shown[0])
            (1...shown.size).each do |k|
              number = g.where("Equal", g.rows(line.map { |l| l == k ? 1 : 0 }, qw), 1, value.(shown[k]), number)
            end
            by = 8 >> sh
            bx = 8 >> sw
            code = if dec != 0
                     [->(n) { n / 100 }, ->(n) { n / 10 % 10 }, ->(n) { n % 10 }]
                   else
                     [->(n) { n >> 4 }, ->(n) { n & 15 }]
                   end
            blocks = GLYPHS.map do |glyph|
              Array.new(by) do |i|
                Array.new(bx) { |j| (0...(1 << sh)).sum { |s| (0...(1 << sw)).sum { |t| glyph[(i << sh) + s][(j << sw) + t] } } }
              end
            end
            count = []
            digits.times do |n|
              by.times { |i| bx.times { |j| 256.times { |value_| count << blocks[code[n].(value_)][i][j] } } }
            end
            key = g.add(g.rows((0...qh).map { |i| (glyph_row[i] ? gy[i] >> sh : 0) * bx * 256 }, qw),
                        g.cols((0...qw).map { |i| ((glyph_col[i] ? nth[i] : 0) * by * bx + (glyph_col[i] ? gx[i] >> sw : 0)) * 256 }, qh))
            isg = product.(glyph_row, glyph_col)
            mean = (0..(1 << (sh + sw))).map { |i| (i * 255) >> (sh + sw) }
            sets = g.table(count, g.add(key, number))
            if mode == 0
              table = mean.map { |m| blend(black[q], a["white"][q], m) }
              drawn = g.table(table, sets)
            else
              table = mean.flat_map do |m|
                (0...256).map do |under|
                  if mode == 1
                    blend(black[q], under, m)
                  else
                    far = a["packed"] != 0 && q == 3 ? 0 : (under > 127 ? 0 : 255)
                    blend(under, far, m)
                  end
                end
              end
              drawn = g.table(table, g.add(g.mul(sets, 256), own))
            end
            v = g.where("Greater", isg, 0, drawn, v)
          end
          v
        end
      end

      # ff_blend_rectangle on one plane: what each of its bytes weighs the colour by
      def rectangle(shape, x, y, w, h, alpha, sh, sw)
        out = Array.new(shift_up(shape[0], sh)) { [0] * shift_up(shape[1], sw) }
        if x < 0
          w += x
          x = 0
        end
        if y < 0
          h += y
          y = 0
        end
        w = [w, shape[1] - x].min
        h = [h, shape[0] - y].min
        return out if w <= 0 || h <= 0 || alpha == 0

        parts = lambda do |at, n, s|
          head = [-at & ((1 << s) - 1), n].min
          [head, (n - head) >> s, (n - head) & ((1 << s) - 1)]
        end
        left, across, right = parts.(x, w, sw)
        top, down, bottom = parts.(y, h, sh)
        cols = (left > 0 ? [left] : []) + [nil] * across + (right > 0 ? [right] : [])
        rows = (top > 0 ? [alpha >> 1] : []) + [alpha] * down + (bottom > 0 ? [alpha >> 1] : [])
        rows.each_with_index do |al, i|
          cols.each_with_index { |part, j| out[(y >> sh) + i][(x >> sw) + j] = part.nil? ? al : (part * al) >> sw }
        end
        out
      end

      # The plane with these [weights, colour] blended over it, one after the other
      def blended(g, plane, rectangles)
        ids = [0] * (plane.h * plane.w)
        tables = [(0...256).to_a]
        rectangles.each do |weights, colour|
          keys = ids.zip(weights.flatten).map { |i, w| i << 32 | w }
          uniq = keys.uniq.sort
          place = uniq.each_with_index.to_h
          ids = keys.map { |k| place[k] }
          tables = uniq.map do |k|
            x = k & 0xffffffff
            x == 0 ? tables[k >> 32] : tables[k >> 32].map { |t| ((((0x1010101 - x) * t + x * colour) & 0xffffffffffffffff) >> 24) & 255 }
          end
        end
        return plane if tables.size == 1 && tables[0] == (0...256).to_a

        g.table(tables.flatten, g.add(g.mul(g.plane(ids.each_slice(plane.w).to_a), 256), plane))
      end

      # The one number that `how` of two makes of all of an image.
      def reduced(g, v, how)
        [3, 2].each do |axis|
          while v.size[axis - 2] > 1
            n = v.size[axis - 2]
            v = how.call(g.pick(v, axis, (0...((n + 1) / 2)).to_a), g.pick(v, axis, ((n / 2)...n).to_a))
          end
        end
        v
      end

      # The sum of all of a Real, halves added to halves
      def added(g, v)
        [3, 2].each do |axis|
          rests = []
          while (axis == 3 ? v.w : v.h) > 1
            n = axis == 3 ? v.w : v.h
            half = n / 2
            rests << g.pick(v, axis, [n - 1]) if n.odd?
            v = g.pick(v, axis, (0...half).to_a) + g.pick(v, axis, (half...(2 * half)).to_a)
          end
          rests.each { |rest| v += rest }
        end
        v
      end

      # The whole number that printf writes the digits of for "%.<decimals>f" of a double v >= 0
      def printed(g, v, decimals)
        scale = 10.0**decimals
        high = v.to(:float32).to(:float64)
        a = high * scale
        b = (v - high) * scale
        n = (a + b).floor
        r = (a - n - 0.5) + b
        whole = n.int
        one = g.flat(1, 1, 1)
        zero = g.flat(1, 1, 0)
        odd = g.sub(whole, g.mul(g.div(whole, 2), 2))
        half = g.real_above(0, r, g.real(zero, :float64), g.real(odd, :float64))
        up = g.real_above(r, 0, g.real(one, :float64), half).int
        g.add(whole, up)
      end

      def pixscope(g, planes, a)
        px, py, sw_, sh_, bx_, by_ = %w[x y w h wx wy].map { |k| a[k] }
        comps, shift_h, shift_w = a.values_at("comps", "shift_h", "shift_w")
        size = [planes[0].h, planes[0].w]
        drawn = (0...comps.size).reject { |q| "ax".include?(comps[q]) }
        n = sw_ * sh_
        cw = 300 / sw_
        ch = 300 / sh_
        off = ((300 - 4 - sw_ * cw) / 2.0).to_i

        picked = planes.each_with_index.map do |plane, q|
          ys = (0...sh_).map { |i| (py + i) >> shift_h[q] }
          xs = (0...sw_).map { |i| (px + i) >> shift_w[q] }
          g.taken(plane, g.plane(ys.map { |y| xs.map { |x| y * plane.w + x } }))
        end

        out = planes.each_with_index.map do |plane, q|
          sh = shift_h[q]
          sw = shift_w[q]
          v = plane
          if drawn.include?(q)
            alpha = a["dark_a"] != 0 ? 0x10203 * a["dark_a"] + 2 : 0
            v = blended(g, v, [[rectangle(size, bx_, by_, 300, 480, alpha, sh, sw), a["dark"][q]]])
          end
          cell = Array.new(v.h) { [0] * v.w }
          sh_.times do |y|
            sw_.times do |x|
              top = (y * ch + 2 + by_) >> sh
              left = (x * cw + off + bx_) >> sw
              (top...[top + shift_up(ch, sh), v.h].min).each do |i|
                (left...[left + shift_up(cw, sw), v.w].min).each { |j| cell[i][j] = y * sw_ + x + 1 }
              end
            end
          end
          here = g.plane(cell)
          v = g.where("Greater", here, 0, g.taken(picked[q], g.clamp(g.sub(here, g.flat(v.h, v.w, 1)), 0, n - 1)), v)
          if drawn.include?(q)
            lines = [["black", px - 2, py - 2, sw_ + 4, 1], ["white", px - 1, py - 1, sw_ + 2, 1], ["white", px - 1, py - 1, 1, sh_ + 2],
                     ["black", px - 2, py - 2, 1, sh_ + 4], ["white", px - 1, py + 1 + sh_, sw_ + 3, 1],
                     ["black", px - 2, py + 2 + sh_, sw_ + 4, 1], ["white", px + 1 + sw_, py - 1, 1, sh_ + 2],
                     ["black", px + 2 + sw_, py - 2, 1, sh_ + 5]]
            v = blended(g, v, lines.map { |c, *r| [rectangle(size, *r, 0x10203 * 255 + 2, sh, sw), a[c][q]] })
          end
          v
        end

        # the numbers that are written
        stats = []
        comps.count("^x").times do |c|
          q = comps.size > 1 ? comps.index((comps.include?("r") ? "rgba" : "yuva")[c]) : 0
          vals = picked[q]
          total = added(g, g.real(vals, :float64)).int
          squares = added(g, g.real(g.mul(vals, vals), :float64))
          average = g.real(total) / n.to_f
          deviation = g.real(vals) - g.pick(g.pick(average, 3, [0] * sw_), 2, [0] * sh_)
          deviation = added(g, deviation.square.to(:float64))
          stats << { avg: printed(g, average.to(:float64), 1), min: reduced(g, vals, g.method(:min)),
                     max: reduced(g, vals, g.method(:max)), rms: printed(g, (squares / n.to_f).sqrt, 1),
                     std: printed(g, (deviation / n.to_f).sqrt, 2) }
        end

        digits = lambda do |v, count|
          (count - 1).downto(0).map do |k|
            d = g.div(v, 10**k)
            g.add(g.clamp(g.sub(d, g.mul(g.div(d, 10), 10)), 0, 9), CODES["0"])
          end
        end
        word = ->(s) { s.chars.map { |c| CODES.fetch(c) } }
        names = comps.include?("r") ? "RGBA" : "YUVA"
        rows = [[bx_ + 28, by_ + 305, "white", word.("CH   AVG    MIN    MAX    RMS")]]
        stats.each_with_index do |s, c|
          avg = digits.(s[:avg], 6)
          rms = digits.(s[:rms], 6)
          rows << [bx_ + 28, by_ + 300 + 15 * (c + 1), "ink#{c}",
                   [*word.("#{names[c]}  "), *avg[0, 5], CODES["."], avg[5], 0, *digits.(s[:min], 5), 0, *digits.(s[:max], 5), 0,
                    *rms[0, 5], CODES["."], rms[5]]]
        end
        rows << [bx_ + 28, by_ + 375, "white", word.("CH   STD")]
        stats.each_with_index do |s, c|
          std = digits.(s[:std], 6)
          rows << [bx_ + 28, by_ + 300 + 15 * (c + 6), "ink#{c}", [*word.("#{names[c]}  "), *std[0, 4], CODES["."], *std[4..]]]
        end

        codes = [g.flat(1, 1, 0)]
        chars = []
        colours = rows.map { |r| r[2] }.uniq.sort
        rows.each do |x, y, colour, what|
          what.each_with_index do |code, k|
            next if code == 0

            codes << (code.is_a?(Integer) ? g.flat(1, 1, code) : code)
            chars << [x + 8 * k, y, colours.index(colour), codes.size - 1]
          end
        end
        codes = g.beside(*codes)

        drawn.each do |q|
          sh = shift_h[q]
          sw = shift_w[q]
          ay_ = 1 << sh
          ax_ = 1 << sw
          # table[glyph][ay][ax][9][9]
          table = SCOPE_GLYPHS.flat_map do |glyph|
            (0...ay_).flat_map do |ay|
              (0...ax_).flat_map do |ax|
                (0...9).flat_map do |i|
                  (0...9).map do |j|
                    total = 0
                    ay_.times do |s|
                      ax_.times do |t|
                        gi = (i << sh) + s - ay
                        gj = (j << sw) + t - ax
                        total += glyph[gi][gj] * 255 if gi >= 0 && gi < 8 && gj >= 0 && gj < 8
                      end
                    end
                    total >> (sh + sw)
                  end
                end
              end
            end
          end
          per = ay_ * ax_ * 81
          blends = colours.flat_map { |c| (0...256).flat_map { |m| (0...256).map { |d| blend(d, a[c][q], m) } } }
          layers = [] # [which character, which place in its block table, which colour, taken]
          v = out[q]
          chars.each do |x, y, colour, place|
            top = y >> sh
            left = x >> sw
            h = shift_up((y & (ay_ - 1)) + 8, sh)
            w = shift_up((x & (ax_ - 1)) + 8, sw)
            cells = (top...[top + h, v.h].min).to_a.product((left...[left + w, v.w].min).to_a)
            layer = layers.find { |l| cells.none? { |i, j| l[3][i][j] } }
            unless layer
              layer = [Array.new(v.h) { [0] * v.w }, Array.new(v.h) { [0] * v.w }, Array.new(v.h) { [0] * v.w },
                       Array.new(v.h) { [false] * v.w }]
              layers << layer
            end
            which, at, hue, taken = layer
            cells.each do |i, j|
              which[i][j] = place
              at[i][j] = (((y & (ay_ - 1)) * ax_ + (x & (ax_ - 1))) * 9 + (i - top)) * 9 + (j - left)
              hue[i][j] = colour
              taken[i][j] = true
            end
          end
          layers.each do |which, at, hue, _|
            code = g.taken(codes, g.plane(which))
            mean = g.table(table, g.add(g.mul(code, per), g.plane(at)))
            key = g.add(g.add(g.mul(g.plane(hue), 65_536), g.mul(mean, 256)), v)
            v = g.table(blends, key)
          end
          out[q] = v
        end
        out
      end
    end

    Nodes.written("pixscope", %w[x y w h wx wy comps shift_h shift_w dark_a dark black white ink0 ink1 ink2 ink3]) do |g, planes, a|
      Scope.pixscope(g, planes, a)
    end
    Nodes.written("datascope", %w[w h x y mode axis components dec comps shift_h shift_w black white yellow gray packed]) do |g, planes, a|
      Scope.datascope(g, planes, a)
    end

    module FFmpeg
      module Scoping
        NAMED = { "qcif" => [176, 144], "cif" => [352, 288], "vga" => [640, 480], "svga" => [800, 600], "xga" => [1024, 768],
                  "hd480" => [852, 480], "hd720" => [1280, 720], "hd1080" => [1920, 1080] }.freeze

        module_function

        # ff_draw_color: the bytes of a colour for each plane
        def drawn_colour(f, rgba)
          named = "rgba".chars.zip(rgba).to_h
          return f.comps.chars.map { |c| named.fetch(c, 0) } if f.comps.include?("r")

          v = rgba[0, 3].map { |c| c / 255.0 }
          kr = 0.299
          kg = 0.587
          kb = 0.114
          bscale = 0.5 / (kb - 1.0)
          rscale = 0.5 / (kr - 1.0)
          matrix = [[kr, kg, kb], [bscale * kr, bscale * kg, 0.5], [0.5, rscale * kg, rscale * kb]]
          yuv = matrix.each_with_index.map do |m, i|
            y = v[0] * m[0] + v[1] * m[1] + v[2] * m[2]
            y *= (i > 0 ? 224.0 : 219.0) / 255.0
            y += (i > 0 ? 128.0 : 16.0) / 255.0
            (y * 255 + 0.5).to_i
          end
          f.comps.chars.map { |c| c == "a" ? rgba[3] : "yuv".include?(c) ? yuv["yuv".index(c)] : yuv[0] }
        end

        def datascope(f, o)
          text = o.fetch("size", "hd720")
          if NAMED.key?(text)
            w, h = NAMED[text]
          elsif text.split("x", -1).size == 2 && text.split("x", -1).all? { |t| t.match?(/\A\d+\z/) && t.to_i > 0 }
            w, h = text.split("x").map(&:to_i)
          else
            raise Error, "datascope: the size #{text}"
          end
          raise Error, "datascope: a picture above 4096 pixels across or down" if w > 4096 || h > 4096

          x = FFmpeg.int_option(o, "x", 0, 0, 2**31 - 1)
          y = FFmpeg.int_option(o, "y", 0, 0, 2**31 - 1)
          mode = FFmpeg.choice(o, "mode", "mono", { "mono" => 0, "0" => 0, "color" => 1, "1" => 1, "color2" => 2, "2" => 2 })
          dec = FFmpeg.choice(o, "format", "hex", { "hex" => 0, "0" => 0, "dec" => 1, "1" => 1 })
          axis = FFmpeg::T.switch(o.fetch("axis", "0")) ? 1 : 0
          components = FFmpeg.int_option(o, "components", 15, 1, 15)
          background = Vision.f32(Vision.f32(FFmpeg.float_option(o, "opacity", 0.75, 0, 1)) * 255).to_i
          f.flush
          comps = f.fmt == "gray" ? "y" : f.comps
          sub = f.sub
          colours = { black: [0, 0, 0, background], white: [255] * 4, yellow: [255, 255, 0, 255], gray: [77, 77, 77, 255] }
                    .transform_values { |rgba| drawn_colour(f, rgba) }
          outs = sub.map { f.name! }
          f.node!("datascope", f.names, outs, w: w, h: h, x: [x, f.w].min, y: [y, f.h].min, mode: mode, axis: axis,
                                              components: components, dec: dec, comps: comps,
                                              packed: RGBA4.include?(f.fmt) ? 1 : 0, shift_h: sub.map(&:last),
                                              shift_w: sub.map(&:first), **colours)
          f.names = outs
          f.be(f.fmt, w, h)
          f.square = true
          nil
        end

        def pixscope(f, o)
          xpos, ypos = %w[x y].map { |k| Vision.f32(FFmpeg.float_option(o, k, 0.5, 0, 1)) }
          wx, wy = %w[wx wy].map { |k| Vision.f32(FFmpeg.float_option(o, k, -1, -1, 1)) }
          sw, sh = %w[w h].map { |k| FFmpeg.int_option(o, k, 7, 1, 80) }
          opacity = Vision.f32(FFmpeg.float_option(o, "o", 0.5, 0, 1))
          raise Error, "pixscope: a frame below 640x480" if f.w < 640 || f.h < 480

          x = Vision.f32(xpos * Vision.f32(f.w - 1)).to_i
          y = Vision.f32(ypos * Vision.f32(f.h - 1)).to_i
          if x + sw >= f.w || y + sh >= f.h
            x = [x, f.w - sw].min
            y = [y, f.h - sh].min
          end
          ww = 300
          wh = 480
          place = ->(room, at) { Vision.f32(Vision.f32(room) * (at >= 0 ? at : -at)).to_i }
          bx = place.(f.w - ww, wx)
          by = place.(f.h - wh, wy)
          if wx < 0 && x + sw >= bx && x + sw <= bx + ww && y + sh >= by && y + sh <= by + wh
            bx = Vision.f32(Vision.f32(f.w - ww) * Vision.f32(1.0 + wx)).to_i
          end
          if wy < 0 && x + sw >= bx && x + sw <= bx + ww && y + sh >= by && y + sh <= by + wh
            by = Vision.f32(Vision.f32(f.h - wh) * Vision.f32(1.0 + wy)).to_i
          end
          if bx + ((ww - 4 - sw * (ww / sw)) / 2.0).to_i < 0
            raise Error, "pixscope: its cells start left of the frame, where 6.1.1 writes into the row above"
          end

          f.flush
          comps = f.fmt == "gray" ? "y" : f.comps
          ink = if comps.include?("r")
                  [[255, 0, 0], [0, 255, 0], [0, 0, 255], [255, 255, 255]]
                else
                  [[255, 255, 255], [0, 0, 255], [255, 0, 0], [255, 255, 255]]
                end
          colours = { black: [0, 0, 0], white: [255, 255, 255] }.merge(ink.each_with_index.to_h { |c, i| [:"ink#{i}", c] })
                                                                 .transform_values { |rgb| drawn_colour(f, [*rgb, 255]) }
          dark_a = Vision.f32(opacity * 255).to_i
          sub = f.sub
          outs = sub.map { f.name! }
          f.node!("pixscope", f.names, outs, x: x, y: y, w: sw, h: sh, wx: bx, wy: by, comps: comps, shift_h: sub.map(&:last),
                                             shift_w: sub.map(&:first), dark_a: dark_a, dark: drawn_colour(f, [0, 0, 0, dark_a]),
                                             **colours)
          f.names = outs
          nil
        end
      end

      filter("pixscope", [*ALL, "yuv440p", *ALPHA, "bgr0"], %w[x y w h o wx wy], &one { |f, o| Scoping.pixscope(f, o) })
      filter("datascope", [*ALL, "yuv440p", *ALPHA, "bgr0"], ["size/s", "x", "y", "mode", "axis", "opacity", "format", "components"],
             &one { |f, o| Scoping.datascope(f, o) })
    end
  end
end
