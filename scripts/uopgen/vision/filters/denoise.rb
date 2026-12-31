# frozen_string_literal: true
# Filters that take noise away: the operators of scripts/vision_filters_denoise.py and their options from
# scripts/vision_ffmpeg_denoise.py. smartblur and sab are not here (they blur with swscale), and v360 goes with the warps.
# Arithmetic on numpy.float32 is Vision.f32 of each step.
require_relative "options"

module UopGen
  module Vision
    module DenoiseOps
      module_function

      def bayer
        [[0, 48, 12, 60, 3, 51, 15, 63], [32, 16, 44, 28, 35, 19, 47, 31], [8, 56, 4, 52, 11, 59, 7, 55],
         [40, 24, 36, 20, 43, 27, 39, 23], [2, 50, 14, 62, 1, 49, 13, 61], [34, 18, 46, 30, 33, 17, 45, 29],
         [10, 58, 6, 54, 9, 57, 5, 53], [42, 26, 38, 22, 41, 25, 37, 21]]
      end

      def pick2(g, v, rows, cols) = g.pick(g.pick(v, 2, rows), 3, cols)

      # White where two of three neighbours have the same bit.
      def bitplanenoise(g, planes, a)
        v = planes[0]
        bit = a["bit"]
        h, w = v.size
        b = g.table((0...256).map { |i| (i >> bit) & 1 }, v)
        over = (0...h).map { |y| y < h - 1 ? y + 1 : h - 2 }
        below = g.pick(b, 2, over)
        edge = g.cols((0...w).map { |x| x == 0 || x == w - 1 ? 1 : 0 }, h)
        side = (0...w).map { |x| x == 0 ? 1 : [x - 1, 0].max }
        other = (0...w).map { |x| x == 0 ? 1 : x == w - 1 ? w - 2 : x + 1 }
        third = g.where("Greater", edge, 0, g.pick(below, 3, other), g.pick(b, 3, other))
        near = [g.pick(b, 3, side), third, below]
        unlike = near.map { |n| g.where("Equal", b, n, 0, 1) }
        [g.where("Greater", g.add(g.add(unlike[0], unlike[1]), unlike[2]), 1, 0, 255)]
      end

      DCT7 = [[1, 1, 1, 2, 1, 1, 1], [-2, -1, 1, 4, 1, -1, -2], [1, -1, -1, 2, -1, -1, 1], [-1, 2, -2, 2, -2, 2, -1]].freeze

      def pp7(g, planes, a)
        v = planes[0]
        around = lambda do |size|
          (0...size).map do |p|
            (-3..3).map do |d|
              at = p + d
              at = -at - 1 if at < 0
              at >= size ? 2 * size - 1 - at : at
            end
          end
        end
        rows = DCT7.map { |k| g.fir(v, 2, around.(v.h), Array.new(v.h, k)) }
        scale = [4, 5, 4, 10]
        root = [2, 3.16227766017]
        total = nil
        16.times do |i|
          c = g.fir(rows[i & 3], 3, around.(v.w), Array.new(v.w, DCT7[i >> 2]))
          if i != 0
            t = (root[i & 1] * root[(i >> 2) & 1] * a["qp"] * 4 - 1).to_i
            rest = g.sub(c, g.clamp(c, -t, t))
            case a["mode"]
            when 0 then c = g.where("Equal", rest, 0, 0, c)
            when 1 then c = rest
            else # twice the rest, which is the number itself from 2 * t on
              size = g.max(c, g.mul(c, -1))
              c = g.where("Greater", size, 2 * t, c, g.mul(rest, 2))
            end
          end
          c = g.mul(c, (1 << 16) / (scale[i >> 2] * scale[i & 3]))
          total = total ? g.add(total, c) : c
        end
        dither = g.plane((0...v.h).map { |y| (0...v.w).map { |x| bayer[y % 8][x % 8] } })
        [g.clamp(g.shr(g.add(g.shr(g.add(total, 1 << 11), 12), dither), 6))]
      end

      # Each pixel of the logo is the mean of the pixels outside of it in a circle around it.
      def removelogo(g, planes, a)
        v = planes[0]
        depth = a["depth"].each_slice(v.w).to_a
        places = []
        depth.each_with_index { |row, y| row.each_with_index { |d, x| places << [y, x, d] if d != 0 } }
        return [v] if places.empty?

        most = places.map { |p| p[2] }.max
        k = (2 * most + 1)**2
        raise Error, "removelogo: #{places.size} pixels of the logo, up to #{most} from its edge" if places.size * k > 3 << 22

        at = []
        used = []
        places.each do |y, x, m|
          x0 = [0, x - m].max
          y0 = [0, y - m].max
          x1 = [v.w - 1, x + m].min
          y1 = [v.h - 1, y + m].min
          got = []
          (y0..y1).each do |j|
            (x0..x1).each do |i|
              # the circle is placed where the square begins, not at the pixel
              got << j * v.w + i if (i - x0 - m)**2 + (j - y0 - m)**2 <= m * m && depth[j][i] == 0
            end
          end
          at << got + Array.new(k - got.size, 0)
          used << Array.new(got.size, 1) + Array.new(k - got.size, 0)
        end
        wide = [1, used.map(&:sum).max].max
        at = at.map { |r| r[0, wide] }
        used = used.map { |r| r[0, wide] }
        total = g.fir(g.mul(g.taken(v, g.plane(at)), g.plane(used)), 3, [(0...wide).to_a], [Array.new(wide, 1)])
        count = used.map(&:sum)
        count_of = g.rows(count.map { |c| [c, 1].max }, 1)
        means = g.over(g.add(total, g.rows(count.map { |c| c / 2 }, 1)), count_of, 255)
        means = g.where("Greater", g.rows(count, 1), 0, means, 255)
        rank = Array.new(v.h) { Array.new(v.w, 0) }
        places.each_with_index { |(y, x, _), n| rank[y][x] = n }
        [g.where("Greater", g.plane(depth), 0, g.taken(means, g.plane(rank)), v)]
      end

      # The mean of the pixels up to r away, each with a weight by how alike the pixels around it are.
      def nlmeans(g, planes, a)
        v = planes[0]
        p = a["patch"]
        r = a["reach"]
        h, w = v.size
        strength = a["h"].to_f
        scale = 1.0 / (strength * strength)
        most = (Math.log(255.0) / scale).to_i
        weights = (0...most).map { |i| Math.exp(-i * scale) } + [0]
        y = (-p...h + p).to_a
        x = (-p...w + p).to_a
        cut = ->(at, size) { at.map { |i| i.clamp(0, size - 1) } }
        here = pick2(g, v, cut.(y, h), cut.(x, w))
        sides = (0..r).flat_map { |dy| (-r..r).map { |dx| [dy, dx] } }.select { |d| (d <=> [0, 0]) > 0 }
        unlike = {}
        sides.each do |dy, dx|
          d = g.sub(pick2(g, v, cut.(y.map { |i| i + dy }, h), cut.(x.map { |i| i + dx }, w)), here)
          d = g.make(d, 0, 65_025, "Mul", d, d)
          [[2, h], [3, w]].each { |axis, size| d = box(g, d, axis, (0...size).to_a, 2 * p + 1) }
          unlike[[dy, dx]] = g.clamp(d, 0, most)
        end
        total = weight = nil
        (sides.reverse.map { |dy, dx| [-dy, -dx] } + sides).each do |dy, dx|
          rows = (0...h).map { |i| i + dy }
          cols = (0...w).map { |i| i + dx }
          # of two pixels, each is as unlike the other
          d = unlike[[dy, dx]] || pick2(g, unlike.fetch([-dy, -dx]), cut.(rows, h), cut.(cols, w))
          d = g.max(d, g.rows(rows.map { |i| i < 0 || i >= h ? most : 0 }, w)) if dy != 0 # what is outside has no weight
          d = g.max(d, g.cols(cols.map { |i| i < 0 || i >= w ? most : 0 }, h)) if dx != 0
          k = g.real_table(weights, d)
          t = k * g.real(pick2(g, v, cut.(rows, h), cut.(cols, w)))
          weight, total = total ? [weight + k, total + t] : [k, t]
        end
        [((total + g.real(v)) / (weight + 1.0) + 0.5).byte]
      end

      # The sums of n pixels from each of `first` on.
      def box(g, v, axis, first, n)
        size = v.size[axis - 2]
        sums = {}
        part = v
        k = 1
        while k <= n
          sums[k] = part
          # at the end it has too much, which none reads
          part = g.add(part, g.pick(part, axis, (0...size).map { |i| [i + k, size - 1].min }))
          k *= 2
        end
        at = first
        total = nil
        sums.keys.sort.reverse_each do |j|
          next if (n & j) == 0

          t = g.pick(sums[j], axis, at.map { |i| [i, size - 1].min })
          total = total ? g.add(total, t) : t
          at = at.map { |i| i + j }
        end
        total
      end

      # --- wavelets

      LOW = [0.037828455506995, -0.023849465019380, -0.110624404418423, 0.377402855612654, 0.852698679009403].freeze
      HIGH = [-0.064538882628938, 0.040689417609558, 0.418092273222212, -0.788485616405664].freeze
      mirrored = ->(k) { (k + k[0...-1].reverse).map { |c| Vision.f32(c) } }
      ANALYSIS = [LOW, HIGH].map(&mirrored).freeze
      BACK = [[-0.064538882628938, -0.040689417609558, 0.418092273222212, 0.788485616405664],
              [-0.037828455506995, -0.023849465019380, 0.110624404418423, 0.377402855612654, -0.852698679009403]].map(&mirrored).freeze
      PAD = 10

      # Which of n numbers are at the places of ffmpeg's buffer, in which they start at 10; -1: none of them.
      def extended(n, left, right)
        at = Array.new(n + 2 * PAD + 40, -1)
        n.times { |i| at[PAD + i] = i }
        first = PAD
        last = PAD - 1 + n
        stop = last
        if left == 2
          first -= 1
          at[first] = at[PAD]
        end
        if right == 2
          last += 1
          at[last] = at[stop]
        end
        first.times do |i|
          first -= 1
          at[first] = at[PAD + 1 + i]
        end
        (2 * PAD - 1 + n - last).times do |i|
          last += 1
          at[last] = at[stop - 1 - i]
        end
        at
      end

      # For each row (or column) the sum of its terms [place, weight], of images: [[image, terms]]
      def lines(g, axis, terms)
        total = nil
        terms.each do |image, rows|
          rows.map(&:size).max.times do |k|
            at = rows.map { |line| k < line.size ? line[k][0] : 0 }
            weights = rows.map { |line| k < line.size ? line[k][1] : 0.0 }
            raise "lines" if at.min < 0

            t = g.pick(image, axis, at)
            t = if weights.all?(weights[0])
                  t * weights[0]
                else
                  t * (axis == 2 ? g.real_rows(weights, t.w, :float32) : g.real_cols(weights, t.h, :float32))
                end
            total = total ? total + t : t
          end
        end
        total
      end

      def split(g, v, axis)
        n = axis == 2 ? v.h : v.w
        at = extended(n, 1, 1)
        low = (n + 1) / 2
        [[ANALYSIS[0], 6, low], [ANALYSIS[1], 8, n / 2]].map do |k, first, count|
          lines(g, axis, [[v, (0...count).map { |i| k.each_with_index.map { |c, j| [at[2 * i + first + j], c] } }]])
        end
      end

      def join(g, low, high, axis)
        n = [low, high].sum { |v| axis == 2 ? v.h : v.w }
        even = n.even?
        stop = ((n + 2) >> 1) + 11
        out = [[low, 9, BACK[0], extended((n + 1) / 2, 1, even ? 2 : 1)],
               [high, 8, BACK[1], extended(n / 2, 2, even ? 1 : 2)]].map do |v, start, k, at|
          rows = Array.new(n) { [] }
          (start...stop).each do |i|
            k.each_with_index do |c, j|
              place = 2 * i - 13 + j - PAD
              rows[place] << [at[i], c] if place >= 0 && place < n
            end
          end
          [v, rows]
        end
        lines(g, axis, out)
      end

      # Wavelets; of each number that is not above the threshold only a part stays.
      def vaguedenoiser(g, planes, a)
        v = planes[0]
        steps = a["steps"]
        threshold = Vision.f32(a["threshold"])
        percent = Vision.f32(a["percent"])
        hundredth = Vision.f32(0.01)
        part = Vision.f32(percent * hundredth)
        frac = Vision.f32(1.0 - part)
        less = lambda do |b|
          size = b.max(b * -1.0)
          case a["method"]
          when 0 then g.real_above(size, threshold, b, b * frac)
          when 1
            rest = size - Vision.f32(Vision.f32(threshold * hundredth) * percent)
            g.real_above(size, threshold, g.real_above(b, 0, rest, rest * -1.0), b * frac)
          else
            squared = Vision.f32(threshold * threshold)
            square = size.square.max(squared) # the maximum changes nothing where it is used
            g.real_above(size, threshold, b * ((square - Vision.f32(squared * part)) / square), b * frac)
          end
        end
        low = g.real(v)
        bands = []
        steps.times do
          left, right = split(g, low, 3)
          (low, down), (side, both) = split(g, left, 2), split(g, right, 2)
          bands << [down, side, both].map { |b| less.(b) }
        end
        low = less.(low)
        bands.reverse_each do |down, side, both|
          low = join(g, join(g, low, down, 2), join(g, side, both, 2), 3)
        end
        [(low + 0.5).byte]
      end

      R2 = Math.sqrt(2)
      FORTH = [[0.6029490182363579, 0.2668641184428723, -0.07822326652898785, -0.01686411844287495, 0.02674875741080976].map { |c| c * R2 },
               [1.115087052456994, -0.5912717631142470, -0.05754352622849957, 0.09127176311424948].map { |c| c / R2 }].freeze
      THERE = [[1.115087052456994, 0.5912717631142470, -0.05754352622849957, -0.09127176311424948].map { |c| c / R2 },
               [0.6029490182363579, -0.2668641184428723, -0.07822326652898785, 0.01686411844287495, 0.02674875741080976].map { |c| c * R2 }].freeze

      def mirror(at, n)
        at.each_with_index.map do |k, i|
          last = n[i] - 1
          while last != 0 && !(k >= 0 && k <= last)
            k = -k
            k += 2 * last if k < 0
          end
          last != 0 ? k : 0
        end
      end

      # In doubles, but two pixels are added as floats.
      def taps(g, p, axis, step, k)
        size = (0...(axis == 2 ? p.h : p.w)).to_a
        first = size.map { |i| i % step }
        place = size.map { |i| i / step }
        n = first.map { |f| (size.size - f + step - 1) / step }
        total = p.to(:float64) * k[0]
        (1...k.size).each do |i|
          near, far = [-i, i].map { |d| mirror(place.map { |x| x + d }, n).each_with_index.map { |x, j| x * step + first[j] } }
          t = g.pick(p, axis, near) + g.pick(p, axis, far)
          total += t.to(:float64) * k[i]
        end
        total
      end

      # Wavelets of the image from each of its places: all bands have its size, and their steps grow.
      def owdenoise(g, planes, a)
        v = planes[0]
        strength = a["strength"].to_f
        halves = ->(p, axis, step) { FORTH.map { |k| taps(g, p, axis, step, k).to(:float32) } }
        whole = lambda do |low, high, axis, step|
          ((taps(g, low, axis, step, THERE[0]) + taps(g, high, axis, step, THERE[1])) * 0.5).to(:float32)
        end
        less = lambda do |b|
          b = b.to(:float64)
          (b - b.clip(-strength, strength)).to(:float32)
        end
        low = g.real(v)
        bands = []
        a["depth"].times do |i|
          left, right = halves.(low, 3, 1 << i)
          low, down = halves.(left, 2, 1 << i)
          high = halves.(right, 2, 1 << i)
          bands << [down, *high].map { |b| less.(b) }
        end
        (a["depth"] - 1).downto(0) do |i|
          down, side, both = bands[i]
          low = whole.(whole.(low, down, 2, 1 << i), whole.(side, both, 2, 1 << i), 3, 1 << i)
        end
        dither = g.real(g.plane((0...v.h).map { |y| (0...v.w).map { |x| bayer[x % 8][y % 8] } }), :float64)
        [(low.to(:float64) + dither * (1.0 / 64) + 1.0 / 128).byte]
      end

      # --- dctdnoiz (vf_dctdnoiz.c), blocks of 8 at every place

      D = [0.353553390593274, 0.461939766255643, 0.191341716182545, 0.707106781186547, 1.38703984532215, 0.275899379282943,
           1.17587560241936, 0.785694958387102, 1.4142135623731, 1.30656296487638, 0.541196100146197].map { |v| Vision.f32(v) }.freeze

      def fdct8(s)
        a, b, c, d, e, f, gg, h = D
        x00, x01, x02, x03 = s[0] + s[7], s[1] + s[6], s[2] + s[5], s[3] + s[4]
        x04, x05, x06, x07 = s[0] - s[7], s[1] - s[6], s[2] - s[5], s[3] - s[4]
        x08, x09, x0a, x0b = x00 + x03, x01 + x02, x00 - x03, x01 - x02
        x0c = x04 * e + x07 * f
        x0d = x05 * gg + x06 * h
        x0e = x05 * -h + x06 * gg
        x0f = x04 * f - x07 * e
        x10, x11 = (x0c - x0d) * a, (x0e - x0f) * a
        [(x08 + x09) * a, (x0c + x0d) * a, x0a * b + x0b * c, (x10 - x11) * d, (x08 - x09) * a, (x10 + x11) * d,
         x0a * c - x0b * b, (x0e + x0f) * a]
      end

      # For each place of the eight, the terms that the C adds to what is there, one after the other: [sign, term]
      def idct8(s)
        a, _, _, d, e, f, gg, h, i, j, k = D
        x00 = s[0] * i
        x01 = s[1] * e + s[7] * f
        x02 = s[2] * j + s[6] * k
        x03 = s[3] * gg + s[5] * h
        x04 = s[4] * i
        x05 = s[3] * -h + s[5] * gg
        x06 = s[2] * k - s[6] * j
        x07 = s[1] * -f + s[7] * e
        x09, x0a, x0b, x0c, x0d = x00 + x04, x01 + x03, x02 * i, x00 - x04, x01 - x03
        x0e, x0f, x10 = (x09 - x0b) * a, (x0c + x0d) * a, (x0c - x0d) * a
        x11, x12, x13 = x06 * i, x05 + x07, x05 - x07
        x14, x15, x16 = (x11 + x12) * a, (x11 - x12) * a, x13 * 0.5
        top, side = (x09 + x0b) * 0.25, x0a * a
        [[[1, top], [1, side]], [[1, (x0f + x15) * d]], [[1, (x0f - x15) * d]], [[1, (x0e + x16) * d]],
         [[1, (x0e - x16) * d]], [[1, (x10 - x14) * d]], [[1, (x10 + x14) * d]], [[1, top], [-1, side]]]
      end

      # Red, green and blue through a transform of their three values, then every block of 8x8 pixels through its DCT, its small
      # coefficients made 0, and back.
      def dctdnoiz(g, planes, a)
        th = Vision.f32(Vision.f32(Vision.f32(a["sigma"].to_f) * 3.0).to_i)
        r, gr, b = planes.map { |v| g.real(v) }
        c3 = [0.5773502691896258, 0.7071067811865475, -0.7071067811865475, 0.4082482904638631, -0.8164965809277261]
             .map { |v| Vision.f32(v) }
        mixed = [r * c3[0] + gr * c3[0] + b * c3[0], r * c3[1] + b * c3[2], r * c3[3] + gr * c3[4] + b * c3[3]]
        h = planes[0].h
        w = planes[0].w
        bh = h - 7
        bw = w - 7
        rows = (0...h).to_a
        cols = (0...w).to_a
        # how many blocks cover a pixel, down and across
        ny = rows.map { |y| [y, bh - 1].min - [y - 7, 0].max + 1 }
        nx = cols.map { |x| [x, bw - 1].min - [x - 7, 0].max + 1 }
        weight = g.real_plane(ny.map { |y| nx.map { |x| 1.0 / (y * x) } })
        inside = (0...8).map do |k|
          [g.real_rows(rows.map { |y| y >= k && y - k < bh ? 1.0 : 0.0 }, w, :float32),
           g.real_cols(cols.map { |x| x >= k && x - k < bw ? 1.0 : 0.0 }, h, :float32)]
        end
        zero = g.real_plane(Array.new(h) { Array.new(w, 0.0) })
        done = mixed.map do |p|
          across = fdct8((0...8).map { |k| g.pick(p, 3, k...bw + k) })
          freq = (0...8).map { |k| fdct8((0...8).map { |j| g.pick(across[k], 2, j...bh + j) }) } # freq[k][j]: column k, row j
          small = lambda do |t| # 0 where |t| < th
            inner = g.op("Where", g.op("Greater", t.name, g.const(-th, :float32)), g.const(0.0, :float32), t.name)
            t.made(g.op("Where", g.op("Greater", g.const(th, :float32), t.name), inner, t.name), t.lo, t.hi)
          end
          kept = freq.map { |col| col.map { |t| small.(t) } }
          # rows: kept[k][j] for the 8 k of a row j, then the columns of what that makes
          half = Array.new(8) { Array.new(8) }
          8.times do |j|
            idct8((0...8).map { |k| kept[k][j] }).each_with_index do |terms, c|
              got = terms[0][1]
              terms.drop(1).each { |sign, t| got = sign > 0 ? got + t : got - t }
              half[c][j] = got
            end
          end
          back = (0...8).map { |c| idct8(half[c]) } # back[c][r]: the terms for the pixel in column c and row r of the block
          total = zero
          7.downto(0) do |row| # the block above comes first, then the block to the left
            7.downto(0) do |c|
              back[c][row].each do |sign, t|
                t = g.pick(g.pick(t, 2, rows.map { |y| (y - row).clamp(0, bh - 1) }), 3, cols.map { |x| (x - c).clamp(0, bw - 1) })
                t = t * inside[row][0] * inside[c][1]
                total = sign > 0 ? total + t : total - t
              end
            end
          end
          total * weight
        end
        x, y, z = done
        out = [x * c3[0] + y * c3[1] + z * c3[3], x * c3[0] + z * c3[4], x * c3[0] + y * c3[2] + z * c3[3]]
        out.map { |v| g.clamp(v.int) }
      end

      # vf_hqdn3d.c: along each row, then down the columns, then from the frame before. A plane, then the state of its pixels as
      # low and high bytes; those are answered again behind the result.
      def hqdn3d(g, planes, a)
        p, low, high = planes
        spatial = a["spatial"]
        temporal = a["temporal"]
        cur = g.add(g.mul(p, 256), 127)
        # the first pixel of the first row, which alone at its place has been through the filter once before the row's recursion
        corner = g.striped([1] + [0] * (p.h - 1), 1)
        corner = g.beside(corner, g.flat(p.h, p.w - 1, 0)) if p.w > 1
        at = g.where("Greater", corner, 0, g.add(cur, spatial[4096]), cur)
        line = g.recur(g.recur(at, 3, spatial), 2, spatial)
        before = g.add(low, g.mul(high, 256))
        before = g.where("Greater", g.add(low, high), 0, before, cur)
        d = g.shr(g.add(g.add(before, g.mul(line, -1)), 65_536), 4)
        made = g.add(line, g.table(temporal, d))
        made = g.clamp(made, 0, 65_535)
        top = g.shr(made, 8)
        [top, g.clamp(g.sub(made, g.mul(top, 256))), top]
      end
    end

    { "bitplanenoise" => %w[bit], "pp7" => %w[qp mode], "removelogo" => %w[depth], "nlmeans" => %w[h patch reach],
      "vaguedenoiser" => %w[threshold method steps percent], "owdenoise" => %w[depth strength], "dctdnoiz" => %w[sigma],
      "hqdn3d" => %w[spatial temporal] }.each do |name, attrs|
      Nodes.written(name, attrs) { |g, planes, a| DenoiseOps.public_send(name, g, planes, a) }
    end

    module FFmpeg
      module DenoiseOptions
        module_function

        def bitplanenoise(f, o)
          raise Error, "bitplanenoise without filter=1 only measures" unless Text.switch(o.fetch("filter", "0"))

          f.sub.size.times do |p|
            raise Error, "bitplanenoise: a plane of #{f.size(p)}" if f.size(p).min < 2

            f.on([p], "bitplanenoise", bit: FFmpeg.int_option(o, "bitplane", 1, 1, 16) - 1)
          end
          nil
        end

        def pp7(f, o)
          qp = FFmpeg.int_option(o, "qp", 0, 0, 64)
          mode = FFmpeg.choice(o, "mode", "medium", { "hard" => 0, "soft" => 1, "medium" => 2, "0" => 0, "1" => 1, "2" => 2 })
          raise Error, "pp7 without qp: it is the decoder's, which the model does not see" if qp == 0

          f.sub.size.times do |p|
            raise Error, "pp7: a plane of #{f.size(p)}" if f.size(p).min < 8

            f.on([p], "pp7", qp: qp, mode: mode)
          end
          nil
        end

        # convert_mask_to_strength_mask: for the pixels of the logo, how far the edge is, made a quarter greater.
        def logo_depth(mask, least)
          d = mask.map { |row| row.map { |v| v > least ? 1 : 0 } }
          h = d.size
          w = d[0].size
          n = 0
          loop do
            n += 1
            grow = []
            (1...h - 1).each do |y|
              (1...w - 1).each do |x|
                grow << [y, x] if d[y][x] >= n && d[y][x + 1] >= n && d[y][x - 1] >= n && d[y + 1][x] >= n && d[y - 1][x] >= n
              end
            end
            break if grow.empty?

            grow.each { |y, x| d[y][x] += 1 }
          end
          (1...h - 1).each { |y| (1...w - 1).each { |x| d[y][x] += d[y][x] >> 2 } }
          raise Error, "removelogo: the logo is too wide" if d.map(&:max).max > 255

          d
        end

        # The mask is a file, which must be a binary PGM of the size of the frames.
        def removelogo(f, o)
          path = o["filename"]
          raise Error, "removelogo: filename is mandatory" if path.nil? || path.empty?

          begin
            data = File.binread(path)
          rescue SystemCallError => e
            raise Error, "removelogo: #{e.message}"
          end
          m = /\AP5\s+(?:#[^\n]*\n\s*)*(\d+)\s+(\d+)\s+255\s/n.match(data)
          unless m && data.bytesize - m.end(0) >= m[1].to_i * m[2].to_i
            raise Error, "removelogo: the mask is read only from a binary PGM file with 255 levels"
          end

          w = m[1].to_i
          h = m[2].to_i
          raise Error, "removelogo: a mask of #{w}x#{h} for frames of #{f.w}x#{f.h}" if [w, h] != [f.w, f.h]
          if w.odd? || h.odd?
            raise Error, "removelogo: frames of an odd size, of which ffmpeg leaves chroma samples unwritten"
          end

          full = logo_depth(data.byteslice(m.end(0), w * h).bytes.each_slice(w).to_a, 16)
          half = (0...h / 2).map do |y|
            (0...w / 2).map do |x|
              (full[2 * y][2 * x] | full[2 * y][2 * x + 1] | full[2 * y + 1][2 * x] | full[2 * y + 1][2 * x + 1]) != 0 ? 1 : 0
            end
          end
          half = logo_depth(half, 0)
          3.times { |p| f.on([p], "removelogo", depth: (p != 0 ? half : full).flatten) }
          nil
        end

        def nlmeans(f, o)
          strength = FFmpeg.float_option(o, "s", 1, 1, 30) * 10
          patch, reach = [["p", 7], ["r", 15]].map { |k, d| FFmpeg.int_option(o, k, d, 0, 99) | 1 }
          small = %w[pc rc].map { |k| FFmpeg.int_option(o, k, 0, 0, 99) }
          small = small.zip([patch, reach]).map { |v, d| v != 0 ? v | 1 : d }
          f.sub.size.times do |p|
            n, r = (p != 0 ? small : [patch, reach]).map { |v| v / 2 }
            if r > 7
              raise Error, "nlmeans: a research window of #{2 * r + 1}, a term for each of #{(2 * r + 1)**2} pixels, " \
                           "whose order decides how the floats are rounded"
            end
            raise Error, "nlmeans: a research window of #{2 * r + 1} on a plane of #{f.size(p)}" if r >= f.size(p).min

            f.on([p], "nlmeans", h: strength.to_s, patch: n, reach: r) if r != 0
          end
          nil
        end

        def vaguedenoiser(f, o)
          if FFmpeg.choice(o, "type", "universal", { "universal" => 0, "bayes" => 1, "0" => 0, "1" => 1 }) != 0
            raise Error, "vaguedenoiser: type=bayes, whose threshold comes from sums over the frame"
          end

          threshold = FFmpeg.float_option(o, "threshold", 2, 0, 1e6)
          percent = FFmpeg.float_option(o, "percent", 85, 0, 100)
          steps = FFmpeg.int_option(o, "nsteps", 6, 1, 32)
          raise Error, "vaguedenoiser: a threshold of #{format('%g', threshold)}" if threshold < 1e-3

          planes = FFmpeg.planes(o, f)
          method = FFmpeg.choice(o, "method", "garrote", { "hard" => 0, "soft" => 1, "garrote" => 2, "0" => 0, "1" => 1, "2" => 2 })
          # as often as the chroma can be halved, if any of it is filtered
          size = f.size(f.sub.size > 1 && FFmpeg.int_option(o, "planes", 15, 0, 15) & 6 != 0 ? 1 : 0).min
          steps = [steps, [1, [15, Math.log2(size).ceil].min].max - 2].min
          raise Error, "vaguedenoiser: planes of #{size} rows or columns" if steps < 1

          planes.each do |p|
            f.on([p], "vaguedenoiser", threshold: Vision.f32(threshold), method: method, steps: steps, percent: Vision.f32(percent))
          end
          nil
        end

        def owdenoise(f, o)
          depth = FFmpeg.int_option(o, "depth", 8, 8, 16)
          strength = %w[luma_strength chroma_strength].map { |k| FFmpeg.float_option(o, k, 1, 0, 1000) }
          if strength[1] <= 0 && f.sub[1] != [0, 0]
            raise Error, "owdenoise with chroma_strength=0: ffmpeg 6.1.1 copies as many columns and rows as the luma has, and aborts"
          end

          [f.sub.size, 3].min.times do |p|
            s = strength[p > 0 ? 1 : 0]
            f.on([p], "owdenoise", depth: [depth, Math.log2(f.size(p).min).to_i].min, strength: s.to_s) if s > 0
          end
          nil
        end

        # Only with a block at every place: with steps between them ffmpeg's threads start their blocks at different rows.
        def dctdnoiz(f, o)
          sigma = FFmpeg.float_option(o, "sigma", 0, 0, 999)
          overlap = FFmpeg.int_option(o, "overlap", -1, -1, 15)
          raise Error, "dctdnoiz: only blocks of 8 (n=3)" if FFmpeg.int_option(o, "n", 3, 3, 4) != 3
          unless [-1, 7].include?(overlap)
            raise Error, "dctdnoiz: an overlap below 7, where what ffmpeg makes depends on the number of its threads"
          end
          raise Error, "dctdnoiz: expr is not supported" unless o.fetch("expr", "").empty?
          raise Error, "dctdnoiz needs 8 columns and 14 rows" if f.w < 8 || f.h < 14

          f.on("rgb".chars.map { |c| f.comps.index(c) }, "dctdnoiz", sigma: sigma.to_s)
          nil
        end

        # precalc_coefs of vf_hqdn3d.c, for 8 bits: 8192 numbers, for differences of -4096 to 4095 sixteenths of a byte.
        def hqdn3d_table(strength)
          gamma = Math.log(0.25) / Math.log(1 - [strength, 252].min / 255.0 - 0.00001)
          table = (-4096...4096).map do |i|
            d = (i * 32 + 15) / 512.0
            ([0.0, 1 - d.abs / 255].max**gamma * 256 * d).round(half: :even)
          end
          unless table.all? { |v| v >= -32_768 && v <= 32_767 }
            raise Error, "hqdn3d: a strength of #{format('%g', strength)} makes a table that 16 bits do not hold"
          end

          table
        end

        def hqdn3d(f, o)
          ls, cs, lt, ct = %w[luma_spatial chroma_spatial luma_tmp chroma_tmp]
                           .map { |k| FFmpeg.float_option(o, k, 0, 0, Float::MAX).to_f }
          ls = 4.0 if ls == 0
          cs = 3.0 * ls / 4.0 if cs == 0
          lt = 6.0 * ls / 4.0 if lt == 0
          ct = lt * cs / ls if ct == 0
          f.sub.size.times do |p|
            spatial, temporal = (p != 0 ? [cs, ct] : [ls, lt]).map { |v| hqdn3d_table(v) }
            states = Array.new(2) { f.state(f.size(p)) }
            f.flush
            out = f.name!
            f.node!("hqdn3d", [f.names[p], *states.map(&:first)], [out, *states.map(&:last)], spatial: spatial, temporal: temporal)
            f.names[p] = out
          end
          nil
        end
      end

      filter("hqdn3d", P4, %w[luma_spatial chroma_spatial luma_tmp chroma_tmp], &one { |f, o| DenoiseOptions.hqdn3d(f, o) })
      filter("bitplanenoise", PLANAR, %w[bitplane filter], &one { |f, o| DenoiseOptions.bitplanenoise(f, o) })
      filter("pp7", PLANAR, %w[qp mode], &one { |f, o| DenoiseOptions.pp7(f, o) })
      filter("removelogo", %w[yuv420p], %w[filename/f], &one { |f, o| DenoiseOptions.removelogo(f, o) })
      filter("nlmeans", PLANAR, %w[s p pc r rc], &one { |f, o| DenoiseOptions.nlmeans(f, o) })
      filter("vaguedenoiser", [*PLANAR, *YUVA, "gbrap"], %w[threshold method nsteps percent planes type],
             &one { |f, o| DenoiseOptions.vaguedenoiser(f, o) })
      filter("dctdnoiz", %w[rgb24 bgr24 gbrp], %w[sigma/s overlap expr/e n], &one { |f, o| DenoiseOptions.dctdnoiz(f, o) })
      filter("owdenoise", [*P4, *YUVA], %w[depth luma_strength/ls chroma_strength/cs], &one { |f, o| DenoiseOptions.owdenoise(f, o) })
    end
  end
end
