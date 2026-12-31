# frozen_string_literal: true
# libswscale 6.1 as it runs on x86-64 with AVX2, in exact integers: scripts/vision_swscale.py in Ruby, name for name.
require "set"

module UopGen
  module Vision
    module Swscale
      YUV = { "yuv420p" => [1, 1], "yuv422p" => [1, 0], "yuv444p" => [0, 0], "yuv440p" => [0, 1] }.freeze
      RGB = { "gbrp" => "gbr", "rgb24" => "rgb", "bgr24" => "bgr" }.freeze
      ALGORITHMS = %w[fast_bilinear bilinear bicubic experimental neighbor area bicublin gauss sinc lanczos spline].freeze
      OTHER = %w[accurate_rnd full_chroma_int full_chroma_inp bitexact print_info].freeze
      MATRICES = {
        "bt709" => [117489, 138438, 13975, 34925], "fcc" => [104448, 132798, 24759, 53109],
        "smpte240m" => [117579, 136230, 16907, 35559], "bt601" => [104597, 132201, 25675, 53279],
        "bt2020" => [110013, 140363, 12277, 42626]
      }.then { |m| m.merge(%w[bt470 smpte170m auto].to_h { |n| [n, m["bt601"]] }) }.freeze
      SPREAD = { "area" => 1, "bicubic" => 4, "bilinear" => 2, "gauss" => 8, "sinc" => 20, "spline" => 20, "experimental" => 8 }.freeze

      module_function

      # The names of sws_flags, as av_opt_set reads them: a name replaces the default, +name adds to it.
      def parse_flags(text)
        flags = Set["bicubic"]
        if text && !text.empty? && !"+-".include?(text[0])
          flags = Set[]
          text = "+#{text}"
        end
        text = text.to_s
        until text.empty?
          sign = text[0]
          text = text[1..]
          at = [text.index("+"), text.index("-")].compact.min || text.size
          name = text[0, at]
          text = text[at..]
          name = "neighbor" if name == "point"
          raise Error, "the scaling flag #{name}" unless ALGORITHMS.include?(name) || OTHER.include?(name)

          flags = sign == "+" ? flags | [name] : flags - [name]
        end
        some = flags & ALGORITHMS
        raise Error, "more than one scaling algorithm: #{some.to_a.sort.join(', ')}" if some.size > 1
        raise Error, "fast_bilinear is not supported: its result depends on the processor" if flags.include?("fast_bilinear")

        flags - ["print_info"] | (some.empty? ? ["bicubic"] : [])
      end

      # --- The weights (initFilter of libswscale/utils.c)

      # C's division, for b > 0.
      def cdiv(a, b) = a >= 0 ? a.div(b) : -(-a).div(b)

      def spline(a, b, c, d, dist)
        while dist > 1.0
          a, b, c, d, dist = 0.0, b + 2.0 * c + 3.0 * d, c + 3.0 * d, -b - 3.0 * c - 6.0 * d, dist - 1.0
        end
        ((d * dist + c) * dist + b) * dist + a
      end

      def coefficient(kind, d, inc, fone, p0, p1)
        f = d * (1.0 / (1 << 30))
        case kind
        when "bicubic"
          b = ((p0.nil? ? 0 : p0) * (1 << 24)).to_i
          c = ((p1.nil? ? 0.6 : p1) * (1 << 24)).to_i
          return 0 if d >= 1 << 31

          dd = d * d >> 30
          ddd = dd * d >> 30
          v = if d < 1 << 30
                (12 * (1 << 24) - 9 * b - 6 * c) * ddd + (-18 * (1 << 24) + 12 * b + 6 * c) * dd + (6 * (1 << 24) - 2 * b) * (1 << 30)
              else
                (-b - 6 * c) * ddd + (6 * b + 30 * c) * dd + (-12 * b - 48 * c) * d + (8 * b + 24 * c) * (1 << 30)
              end
          cdiv(v, (1 << 54).div(fone))
        when "experimental"
          a = p0.nil? ? 1.0 : p0
          c = f < 1.0 ? Math.cos(f * Math::PI) : -1.0
          c = c < 0.0 ? -Text.pow(-c, a) : Text.pow(c, a)
          ((c * 0.5 + 0.5) * fone).to_i
        when "area"
          d2 = d - (1 << 29)
          v = d2 * inc < -(1 << 45) ? 1 << 46 : (d2 * inc < 1 << 45 ? -d2 * inc + (1 << 45) : 0)
          v * (fone >> 46)
        when "gauss" then ((2.0**(-(p0.nil? ? 3.0 : p0) * f * f)) * fone).to_i
        when "sinc" then ((d != 0 ? Math.sin(f * Math::PI) / (f * Math::PI) : 1.0) * fone).to_i
        when "lanczos"
          p = p0.nil? ? 3.0 : p0
          return 0 if f > p

          ((d != 0 ? Math.sin(f * Math::PI) * Math.sin(f * Math::PI / p) / (f * f * Math::PI * Math::PI / p) : 1.0) * fone).to_i
        when "bilinear" then [(1 << 30) - d, 0].max * (fone >> 30)
        else
          p = -2.196152422706632
          (spline(1.0, 0.0, p, -p - 1.0, f) * fone).to_i
        end
      end

      # [first pixel, weights] for each pixel of the result. vec: a filter of the source (SwsFilter), which the weights are
      # convolved with.
      def init_filter(inc, src, dst, align, one, kind, params, src_pos, dst_pos, bitexact, vec = nil)
        ratio = src.div(dst)
        fone = 1 << (54 - [ratio != 0 ? ratio.bit_length - 1 : 0, 8].min)
        p0, p1 = params
        if (inc - 0x10000).abs < 10 && src_pos == dst_pos
          at = (0...dst).to_a
          rows = Array.new(dst) { [fone] }
        elsif kind == "neighbor" || (kind == "area" && inc <= 1 << 16)
          n = kind == "neighbor" ? 1 : 2
          x = ((dst_pos * inc) >> 8) - ((src_pos * 0x8000) >> 7)
          at = []
          rows = []
          dst.times do
            xx = (x - ((n - 1) << 15) + (1 << 15)) >> 16
            at << xx
            rows << (n == 1 ? [fone] : (0...2).map { |j| [fone - ((xx + j) * (1 << 16) - x).abs * (fone >> 16), 0].max })
            x += inc
          end
        else
          factor = if kind == "lanczos" && !p0.nil? then (2 * p0).ceil
                   elsif kind == "lanczos" then 6
                   else SPREAD.fetch(kind)
                   end
          n = inc <= 1 << 16 ? 1 + factor : 1 + (factor * src + dst - 1).div(dst)
          n = [[n, src - 2].min, 1].max
          x = ((dst_pos * inc) >> 7) - ((src_pos * 0x10000) >> 7)
          at = []
          rows = []
          known = {}
          dst.times do
            xx = cdiv(x - (n - 2) * (1 << 16), 1 << 17)
            at << xx
            row = []
            n.times do |j|
              d = ((xx + j) * (1 << 17) - x).abs << 13
              d = (d * dst).div(src) if inc > 1 << 16
              known[d] ||= coefficient(kind, d, inc, fone, p0, p1)
              row << known[d]
            end
            rows << row
            x += 2 * inc
          end
        end
        unless vec.nil?
          size = rows[0].size
          at = at.map { |p| p + (size - 1).div(2) - (size + vec.size - 2).div(2) }
          rows = rows.map do |row|
            got = [0] * (size + vec.size - 1)
            vec.each_with_index do |c, k|
              row.each_with_index { |f, j| got[k + j] = (got[k + j].to_f + c * f.to_f).to_i } # int64_t += double
            end
            got
          end
        end
        size = rows[0].size
        least = 0
        (dst - 1).downto(0) do |i| # near zeros go
          row = rows[i]
          cut = 0
          few = size
          size.times do
            cut += row[0].abs
            break if cut > 0.002 * fone || (i < dst - 1 && at[i] >= at[i + 1])

            row.push(0)
            row.shift
            at[i] += 1
          end
          cut = 0
          (size - 1).downto(1) do |j|
            cut += row[j].abs
            break if cut > 0.002 * fone

            few -= 1
          end
          least = [least, few].max
        end
        align = 1 if least == 1 && align == 2
        n = (least + align - 1) & ~(align - 1)
        raise Error, "scale: too great a reduction" if n >= 256

        out = []
        rows.each_with_index do |row, i|
          row = (0...n).map { |j| j >= size || (bitexact && j >= least) ? 0 : row[j] }
          if at[i] < 0
            (1...n).each do |j|
              left = [j + at[i], 0].max
              v = row[j]
              row[j] = 0
              row[left] += v
            end
            at[i] = 0
          end
          if at[i] + n > src
            shift = at[i] + [n - src, 0].min
            acc = 0
            (n - 1).downto(0) do |j|
              if at[i] + j >= src
                acc += row[j]
                row[j] = 0
              end
            end
            row = (0...n).map { |j| j < shift ? 0 : row[j - shift] } if shift >= 0
            at[i] -= shift
            row[src - 1 - at[i]] += acc
          end
          total = (row.sum + one.div(2)).div(one)
          total = 1 if total == 0
          error = 0
          whole = []
          row.each do |v|
            v += error
            q = v >= 0 ? cdiv(v + (total >> 1), total) : cdiv(v - (total >> 1), total)
            whole << q
            error = v - q * total
          end
          out << whole
        end
        [at, out]
      end

      def places(at, k) = at.map { |p| (0...k[0].size).map { |j| p + j } }

      # A gray plane scaled to its own size with the source filter `vec` in both directions, with flags=bicubic or point: rows
      # in 15 bits, then columns as scale() does them (the last two rows in C).
      def blurred(g, v, vec)
        at, k = init_filter(1 << 16, v.w, v.w, 4, 1 << 14, "bicubic", [nil, nil], 128, 128, false, vec)
        across = g.clamp(g.shr(g.fir(v, 3, places(at, k), k), 7), -2**31, 32767)
        at, k = init_filter(1 << 16, v.h, v.h, 2, 1 << 12, "bicubic", [nil, nil], 128, 128, false, vec)
        at = places(at, k)
        n = k[0].size
        return g.clamp(g.shr(g.add(g.pick(across, 2, at.map { |p| [p[0], across.h - 1].min }), 64), 7)) if n == 1

        cut = [v.h - 2, 0].max
        parts = []
        parts << g.clamp(g.shr(g.fir(across, 2, at[0, cut], k[0, cut], (64 + 8 * (n - 1)) >> 4, 16), 3)) if cut > 0
        parts << g.clamp(g.shr(g.fir(across, 2, at[cut..], k[cut..], 64 << 12), 19)) if cut < v.h
        parts.size == 1 ? parts[0] : g.stack(*parts)
      end

      # --- One conversion

      def place(shrink, pos, vertical)
        pos = vertical && shrink == 1 ? 128 : (128 << shrink) - 128 if pos == -513
        (pos + 128) >> shrink
      end

      # The weights of r, g, b for Y, U, V, in 15 bits (fill_rgb2yuv_table).
      def to_yuv(table)
        one = 1 << 15
        if table == MATRICES["bt601"]
          of = ->(c, k) { (c * k / 255 * one + 0.5).to_i }
          return [[of.(0.299, 219), of.(0.587, 219), of.(0.114, 219)], [-of.(0.169, 224), -of.(0.331, 224), of.(0.5, 224)],
                  [of.(0.5, 224), -of.(0.419, 224), -of.(0.081, 224)]]
        end
        rdiv = ->(a, b) { a >= 0 ? cdiv(a + (b >> 1), b) : cdiv(a - (b >> 1), b) }
        vr, ub, ug, vg = table[0], table[1], -table[2], -table[3]
        big = 65536
        w = rdiv.(big * big * ug, ub)
        v = rdiv.(big * big * vg, vr)
        z = big * big - w - v
        cy = rdiv.((big * 255).div(219) * z, big)
        cu = rdiv.(ub * z, big)
        cv = rdiv.(vr * z, big)
        [[-rdiv.(one * v, cy), rdiv.(one * big * big, cy), -rdiv.(one * w, cy)],
         [rdiv.(one * v, cu), -rdiv.(one * big * big, cu), rdiv.(one * (z + w), cu)],
         [rdiv.(one * (v + z), cv), -rdiv.(one * big * big, cv), rdiv.(one * w, cv)]]
      end

      def int16(f)
        r = (f + (1 << 15)) >> 16
        [-0x7FFF, [r, 0x7FFF].min].max
      end

      # The numbers of ff_yuv2rgb_c_init_tables.
      class Back
        attr_reader :y, :off9, :off3, :rv, :gv, :gu, :bu, :cy, :oy, :first, :t

        def initialize(table, full)
          s = Swscale
          crv, cbu, cgu, cgv = table[0], table[1], -table[2], -table[3]
          cy, oy = 1 << 16, 0
          if full
            crv, cbu = (crv * 224).div(255), (cbu * 224).div(255)
            cgu, cgv = s.cdiv(cgu * 224, 255), s.cdiv(cgv * 224, 255)
          else
            cy, oy = (cy * 255).div(219), 16 << 16
          end
          @y, @off9, @off3 = s.int16(cy << 13), s.int16(oy << 9), s.int16(oy << 3)
          @rv, @gv, @gu, @bu = [crv, cgv, cgu, cbu].map { |c| s.int16(c << 13) }
          @cy, @oy, @first = cy, oy, (full ? 384 : 326) + 512
          @t = [crv, cgv, cgu, cbu].map { |c| s.cdiv((c << 16) + 0x8000, cy) }
        end
      end

      # The sum of image * weight, and half, >> 22 and cut to 8 bits. swscale adds in 32 bits, which can wrap where the
      # weights of the scaling overshoot; the sum here is of the upper and lower parts of the images, and wraps where that
      # one does.
      def matrix(g, terms)
        split = terms.map do |v, k|
          high = g.shr(v, 11)
          low = g.sub(v, g.mul(high, 1 << 11))
          low.lo, low.hi = 0, 2047
          [high, low, k]
        end
        q = g.shr(g.add(g.sum(split.map { |h, _, k| [h, k] }),
                        g.shr(g.sum(split.map { |_, l, k| [l, k] }, 1 << 21), 11)), 11)
        least = terms.sum { |v, k| [v.lo * k, v.hi * k].min } + (1 << 21)
        most = terms.sum { |v, k| [v.lo * k, v.hi * k].max } + (1 << 21)
        if least < -2**31 || most >= 2**31
          turns = g.shr(g.add(q, 512), 10)
          q = g.sub(q, g.mul(turns, 1024))
          q.lo, q.hi = -512, 511
        end
        g.clamp(q)
      end

      def ceil_shift(n, s) = -(-n >> s)

      # a: width, height, flags, in_format, out_format, in_range and out_range (1: full), in_matrix and out_matrix (names),
      # params.
      def scale(g, planes, a)
        src, dst, flags = a["in_format"], a["out_format"], parse_flags(a["flags"])
        w, h = a["width"], a["height"]
        first = planes[0]
        known = ["gray", *YUV.keys, *RGB.keys]
        raise Error, "scale from #{src} to #{dst}" unless known.include?(src) && known.include?(dst)

        want = if src == "gray" then [[0, 0]]
               elsif RGB.key?(src) then [[0, 0]] * 3
               else [[0, 0]] + [YUV[src]] * 2
               end
        if planes.map(&:size) != want.map { |x, y| [ceil_shift(first.h, y), ceil_shift(first.w, x)] }
          raise Error, "planes of #{planes.map { |v| "#{v.w}x#{v.h}" }.join(', ')} are no #{src}"
        end
        raise Error, "scale to #{w}x#{h}" if w < 1 || h < 1

        params = a["params"].map { |p| p.nan? ? nil : p }
        inv = MATRICES.fetch(a["in_matrix"]) { |k| raise Error, "the colour matrix #{k}" }
        table = MATRICES.fetch(a["out_matrix"]) { |k| raise Error, "the colour matrix #{k}" }
        kind = (flags & ALGORITHMS).first
        accurate, exact = flags.include?("accurate_rnd"), flags.include?("bitexact")
        s_rgb, d_rgb = RGB.key?(src), RGB.key?(dst)
        s_full = !s_rgb && a["in_range"] != 0 ? 1 : 0
        d_full = !d_rgb && a["out_range"] != 0 ? 1 : 0
        same = [first.h, first.w] == [h, w]
        raise Error, "scale from one YUV matrix to another" if !s_rgb && !d_rgb && inv != table

        s_sub, d_sub = YUV.fetch(src, [0, 0]), YUV.fetch(dst, [0, 0])
        if same && (s_full == d_full || d_rgb)
          return RGB[dst].chars.map { |c| planes[RGB[src].index(c)] } if s_rgb && d_rgb
          if %w[yuv420p yuv422p].include?(src) && %w[rgb24 bgr24].include?(dst) && !accurate && h.even?
            return fast(g, planes, Back.new(inv, s_full != 0), dst, src == "yuv420p")
          end
          if src == "bgr24" && dst == "yuv420p" && !accurate && w.even?
            raise Error, "bgr24 to yuv420p is only supported with the flag accurate_rnd"
          end
          if !s_rgb && !d_rgb && (src == dst || [src, dst].include?("gray") || s_sub == d_sub)
            grey = dst != "gray" && src == "gray" ? Array.new(2) { g.flat(ceil_shift(h, d_sub[1]), ceil_shift(w, d_sub[0]), 128) } : []
            return dst == "gray" ? planes[0, 1] : planes + grey
          end
        end
        whole = d_rgb && (flags.include?("full_chroma_int") || w.odd? || s_sub == [0, 0] || dst == "gbrp")
        d_sub = [1, 0] if d_rgb && !whole
        s_sub = [1, 0] if s_rgb && !flags.include?("full_chroma_inp") && w >> d_sub[0] <= first.w >> 1
        raise Error, "scale to bgr24 is only supported with the flag bitexact, or full_chroma_int" if dst == "bgr24" && !whole && !exact

        chroma = src != "gray" && dst != "gray"
        chr = nil
        if s_rgb
          r, gr, b = "rgb".chars.map { |c| planes[RGB[src].index(c)] }
          weights = to_yuv(table)
          half = s_sub[0]
          lum = g.shr(g.sum([r, gr, b].zip(weights[0]), 0x801 << 8), 9)
          if chroma
            if half != 0
              n = first.w >> 1
              raise Error, "scale: a chroma of half the width, of RGB frames of an odd width, reads past the row" if first.w.odd?

              r, gr, b = [r, gr, b].map { |v| g.add(g.pick(v, 3, (0...n).map { |i| 2 * i }), g.pick(v, 3, (0...n).map { |i| 2 * i + 1 })) }
            end
            chr = weights[1..].map { |k| g.shr(g.sum([r, gr, b].zip(k), 0x4001 << (8 + half)), 9 + half) }
          end
        else
          lum, chr = planes[0], planes[1..]
        end
        shift = s_rgb ? 13 : 7

        across = lambda do |v, n, pos|
          inc = ((v.w << 16) + (n >> 1)).div(n)
          at, k = init_filter(inc, v.w, n, 4, 1 << 14, pos[0], params, pos[1], pos[2], exact)
          g.clamp(g.shr(g.fir(v, 3, places(at, k), k), shift), -2**31, 32767)
        end
        kinds = kind == "bicublin" ? %w[bicubic bilinear] : [kind, kind]
        lum = across.(lum, w, [kinds[0], 128, 128])
        convert = s_full != d_full && !d_rgb
        if convert
          lum = s_full != 0 ? g.shr(g.add(g.mul(lum, 14071), 33561947), 14) : g.shr(g.add(g.mul(g.clamp(lum, -2**31, 30189), 19077), -39057361), 14)
        end
        if chroma
          chr = chr.map do |v|
            across.(v, ceil_shift(w, d_sub[0]), [kinds[1], place(s_sub[0], -513, false), place(d_sub[0], -513, false)])
          end
          if convert
            chr = chr.map do |v|
              s_full != 0 ? g.shr(g.add(g.mul(v, 1799), 4081085), 11) : g.shr(g.add(g.mul(g.clamp(v, -2**31, 30775), 4663), -9289992), 12)
            end
          end
        end

        down = lambda do |n, m, pos|
          inc = ((n << 16) + (m >> 1)).div(m)
          at, k = init_filter(inc, n, m, 2, 1 << 12, pos[0], params, pos[1], pos[2], exact)
          [places(at, k), k]
        end
        y_rows = down.(lum.h, h, [kinds[0], 128, 128])
        c_rows = nil
        if chroma || (!d_rgb && dst != "gray")
          c_rows = down.(chroma ? chr[0].h : first.h, ceil_shift(h, d_sub[1]), [kinds[1], place(s_sub[1], -513, true), place(d_sub[1], -513, true)])
        end
        return packed(g, lum, chroma ? chr : nil, y_rows, chroma ? c_rows : nil, Back.new(inv, s_full != 0), dst, whole) if d_rgb

        rows = lambda do |v, at, k, sub|
          n = k[0].size
          if n == 1 # yuv2plane1
            next g.clamp(g.shr(g.add(g.pick(v, 2, at.map { |p| [p[0], v.h - 1].min }), 64), 7))
          end
          cut = accurate || exact ? 0 : (0...at.size).count { |y| (y << sub) < h - 2 }
          parts = []
          parts << g.clamp(g.shr(g.fir(v, 2, at[0, cut], k[0, cut], (64 + 8 * (n - 1)) >> 4, 16), 3)) if cut > 0
          parts << g.clamp(g.shr(g.fir(v, 2, at[cut..], k[cut..], 64 << 12), 19)) if cut < at.size
          parts.size == 1 ? parts[0] : g.stack(*parts)
        end
        out = [rows.(lum, *y_rows, 0)]
        if chroma
          out += chr.map { |v| rows.(v, *c_rows, d_sub[1]) }
        elsif dst != "gray" # the rows that swscale fills for gray, scaled like others: their sum may be rounded away from 128
          n, m = ceil_shift(h, d_sub[1]), c_rows[1][0].size
          cut = accurate || exact || m == 1 ? 0 : (0...n).count { |y| (y << d_sub[1]) < h - 2 }
          values = c_rows[1][0, cut].map do |k|
            [[(((64 + 8 * (m - 1)) >> 4) + k.sum { |c| ((1 << 14) * c) >> 16 }) >> 3, 0].max, 255].min
          end
          out += [g.striped(values + [128] * (n - cut), ceil_shift(w, d_sub[0]))] * 2
        end
        out
      end

      # yuv_2_rgb.asm: every two pixels, and with 4:2:0 every two rows, have the same chroma.
      def fast(g, planes, k, dst, halved)
        y, u, v = planes
        u, v = [u, v].map do |c|
          g.pick(g.pick(c, 2, (0...y.h).map { |i| i >> (halved ? 1 : 0) }), 3, (0...y.w).map { |i| i >> 1 })
        end
        high = ->(x, off, c) { g.shr(g.mul(g.add(g.mul(x, 8), -off), c), 16) }
        y = high.(y, k.off3, k.y)
        green = g.add(high.(u, 1024, k.gu), high.(v, 1024, k.gv))
        of = { "r" => high.(v, 1024, k.rv), "g" => green, "b" => high.(u, 1024, k.bu) }
        RGB[dst].chars.map { |c| g.clamp(g.add(y, of[c])) }
      end

      def packed(g, lum, chroma, y_rows, c_rows, k, dst, whole)
        n = y_rows[1][0].size
        m = chroma ? c_rows[1][0].size : 1
        round = whole ? 1 << 9 : 1 << 18
        y_w = y_rows[1]
        c_w = chroma ? c_rows[1] : nil
        if chroma && dst != "gbrp" && m == 2 && n <= 2
          (n == 2 ? [c_w, y_w] : [c_w]).each do |rows|
            unless rows.all? { |r| r.sum == 4096 && r[1] >= 0 && r[1] <= 4096 }
              raise Error, "scale to RGB with these two weights for each row is not supported"
            end
          end
          if n == 2
            round = 0 # yuv2rgb_2: no rounding
          else
            c_w = c_w.map { |r| r[1] >= 2048 ? [2048, 2048] : [4096, 0] } # yuv2rgb_1: the mean of two rows, or the first
          end
        elsif !chroma && dst != "gbrp" && n == 2
          raise Error, "scale of gray to packed RGB with two weights for each row is not supported"
        end
        y = g.fir(lum, 2, y_rows[0], y_w, round)
        if whole
          y = [g.add(g.shr(y, 10), -k.off9), k.y]
          return [matrix(g, [y])] * 3 unless chroma

          u, v = chroma.map { |c| g.shr(g.fir(c, 2, c_rows[0], c_w, round - (128 << 19)), 10) }
          of = { "r" => [y, [v, k.rv]], "g" => [y, [v, k.gv], [u, k.gu]], "b" => [y, [u, k.bu]] }
          return RGB[dst].chars.map { |c| matrix(g, of[c]) }
        end
        y = g.shr(y, 19)
        double = (0...lum.w).map { |i| i >> 1 }
        u, v = chroma.map { |c| g.pick(g.clamp(g.shr(g.fir(c, 2, c_rows[0], c_w, round), 19)), 3, double) }
        rv, gv, gu, bu = k.t
        part = ->(x, c) { g.add(g.shr(g.mul(x, c), 16), -(c >> 9)) }
        of = { "r" => part.(v, rv), "g" => g.add(part.(u, gu), part.(v, gv)), "b" => part.(u, bu) }
        # the table holds pixel i = (-(384 << 16) - 512 * cy - oy + i * cy) >> 16, cut to 8 bits
        base = -(384 << 16) - 512 * k.cy - k.oy + 0x8000 + k.first * k.cy
        RGB[dst].chars.map { |c| g.clamp(g.shr(g.add(g.mul(g.add(y, of[c]), k.cy), base), 16)) }
      end

      Nodes.written("scale", %w[width height flags in_format out_format in_range out_range in_matrix out_matrix params]) do |g, planes, a|
        scale(g, planes, a)
      end
    end
  end
end
