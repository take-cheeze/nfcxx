# frozen_string_literal: true
# Filters that read a pixel at a place they compute, and others with more than 32 bits: the operators of
# scripts/vision_filters_warp.py (not chromakey, haldclut and colorspace) in Ruby, making the same nodes in the same order.
require "fiddle"
require_relative "options"

module UopGen
  module Vision
    module WarpOps
      module_function

      def f32(x) = Vision.f32(x)

      # sinf and cosf of the C library, as vision_filters_key.libm has them.
      def libm_f(name)
        (@libm_f ||= {})[name] ||= begin
          @libm ||= Fiddle.dlopen("libm.so.6")
          Fiddle::Function.new(@libm[name], [Fiddle::TYPE_FLOAT], Fiddle::TYPE_FLOAT)
        end
      end

      def arange(n) = (0...n).to_a

      def minimum(v, most) = v.map { |x| [x, most].min }

      # The lower bits of a number, of a negative one as in C.
      def low(g, v, bits) = g.clamp(g.sub(v, g.mul(g.shr(v, bits), 1 << bits)), 0, (1 << bits) - 1)

      def all(g, *bits) = bits.drop(1).reduce(bits[0]) { |a, b| g.min(a, b) }

      # 1 where y is a row and x a column of h x w, else 0.
      def within(g, y, x, h, w)
        above = [y, x].map { |v| g.where("Greater", v, -1, 1, 0) }
        below = [[y, h], [x, w]].map { |v, n| g.where("Greater", v, n - 1, 0, 1) }
        all(g, *above, *below)
      end

      def or_fill(g, inside, v, fill) = g.clamp(g.where("Equal", inside, 1, v, fill))

      def distance(g, a, b)
        d = g.sub(g.max(a, b), g.min(a, b))
        d.lo, d.hi = [d.lo, 0].max, [d.hi, 255].min
        d
      end

      # The pixels at (y, x), one to the right, one below, and both, in the plane.
      def corners(g, v, y, x)
        y0, y1, x0, x1 = [[y, v.h], [x, v.w]].flat_map { |p, n| [0, 1].map { |d| g.clamp(g.add(p, d), 0, n - 1) } }
        [g.at(v, y0, x0), g.at(v, y0, x1), g.at(v, y1, x0), g.at(v, y1, x1)]
      end

      def half(v) = v >= 0 ? v.div(2) : -(-v).div(2)

      def rotate(g, planes, a)
        (c, s), h, w = a["turn"], a["height"], a["width"]
        ih, iw = planes[0].size
        x0 = half(-(w - 1) * c) + half(-(h - 1) * s) + half(65_536 * (iw - 1))
        y0 = half((w - 1) * s) + half(-(h - 1) * c) + half(65_536 * (ih - 1))
        x = g.add(g.rows(arange(h).map { |j| x0 + j * s }, w), g.cols(arange(w).map { |i| i * c }, h))
        y = g.add(g.rows(arange(h).map { |j| y0 + j * c }, w), g.cols(arange(w).map { |i| -i * s }, h))
        row, col = g.shr(y, 16), g.shr(x, 16)
        inside = within(g, g.add(row, 1), g.add(col, 1), ih + 2, iw + 2)
        planes.zip(a["fill"]).map do |v, fill|
          if a["bilinear"] != 0
            # the first pixel is cut to the plane and then the next one is taken, unlike corners
            r0, c0 = g.clamp(row, 0, ih - 1), g.clamp(col, 0, iw - 1)
            r1, c1 = g.clamp(g.add(r0, 1), 0, ih - 1), g.clamp(g.add(c0, 1), 0, iw - 1)
            fx, fy = low(g, x, 16), g.long(low(g, y, 16))
            top, bottom = [r0, r1].map { |r| g.add(g.mul(g.at(v, r, c0), 65_536), g.mul(g.sub(g.at(v, r, c1), g.at(v, r, c0)), fx)) }
            t = g.shr(g.add(g.mul(g.long(top), 65_536), g.mul(g.sub(g.long(bottom), g.long(top)), fy)), 32)
            t = g.short(g.clamp(t))
          else
            t = g.at(v, g.clamp(row, 0, ih - 1), g.clamp(col, 0, iw - 1))
          end
          or_fill(g, inside, t, fill)
        end
      end

      def shear(g, planes, a)
        v = planes[0]
        shx, shy = a["shear"].map { |k| f32(k) }
        hsub, vsub = a["step"]
        h, w = v.size
        fill = a["fill"]
        return [g.flat(h, w, fill)] if h < 2 || w < 2

        wx = f32(f32(f32(f32(vsub * shx) * h) * 0.5) / hsub)
        wy = f32(f32(f32(f32(hsub * shy) * w) * 0.5) / vsub)
        wx, wy = f32(wx.to_i), f32(wy.to_i) if a["bilinear"] == 0
        ys, xs = arange(h).map(&:to_f), arange(w).map(&:to_f)
        x = g.real_cols(xs, h, :float32) + g.real_rows(ys.map { |p| f32(f32(f32(vsub * shx) * p) / hsub) }, w, :float32) - wx
        y = g.real_rows(ys, w, :float32) + g.real_cols(xs.map { |p| f32(f32(f32(hsub * shy) * p) / vsub) }, h, :float32) - wy
        if a["bilinear"] != 0
          positive = [x, y].map { |p| g.above(0.0, p, 0, 1) }
          under = [[x, w], [y, h]].map { |p, n| g.above((n - 1).to_f, p, 1, 0) }
          inside = all(g, *positive, *under)
          col, row = x.clip(0, w - 1).int, y.clip(0, h - 1).int
          du, dv = x - g.real(col), y - g.real(row)
          weights = [du.rsub(1) * dv.rsub(1), du * dv.rsub(1), du.rsub(1) * dv, du * dv]
          terms = weights.zip(corners(g, v, row, col)).map { |k, p| k * g.real(p) }
          t = terms.drop(1).reduce(terms[0]) { |p, q| p + q }.nearest
        else
          col, row = x.int, y.int
          inside = within(g, row, col, h - 1, w - 1)
          t = g.at(v, g.clamp(row, 0, h - 1), g.clamp(col, 0, w - 1))
        end
        [or_fill(g, inside, t, fill)]
      end

      def lenscorrection(g, planes, a)
        v = planes[0]
        h, w = v.size
        cx, cy = a["center"].map { |c| Float(c) }
        k1, k2 = a["k"].map { |k| (Float(k) * (1 << 24)).to_i }
        cx, cy = (cx * w).to_i, (cy * h).to_i
        offx, offy = arange(w).map { |i| i - cx }, arange(h).map { |i| i - cy }
        r2inv = (4 << 60).div(w * w + h * h)
        d2 = g.long(g.add(g.rows(offy.map { |i| i * i }, w), g.cols(offx.map { |i| i * i }, h)))
        r2 = g.shr(g.add(g.mul(d2, r2inv), 1 << 31), 32)
        r4 = g.shr(g.add(g.mul(r2, r2), 1 << 27), 28)
        factor = g.shr(g.add(g.add(g.mul(r2, k1), g.mul(r4, k2)), (1 << 27) + (1 << 52)), 28)
        x, y = [g.cols(offx, h), g.rows(offy, w)].map { |p| g.add(g.mul(factor, g.long(p)), 1 << 23) }
        col, row = g.short(g.add(g.shr(x, 24), cx)), g.short(g.add(g.shr(y, 24), cy))
        inside = within(g, row, col, h, w)
        if a["bilinear"] != 0
          most = (1 << 24) - 1
          # How far behind the pixel, * 2^24. On the left it is counted from the other side.
          part = lambda do |p, off, spread, size|
            back = low(g, g.add(g.mul(p, -1), 1 << 24), 24) # of -factor * offset + 2^23
            g.where("Greater", g.public_send(spread, off, size), -1, low(g, p, 24), g.add(g.mul(back, -1), most))
          end
          du, dv = part.(x, offx, :cols, h), part.(y, offy, :rows, w)
          p = corners(g, v, row, col).map { |q| g.long(q) }
          nu, nv = g.add(g.mul(du, -1), most), g.add(g.mul(dv, -1), most)
          top, bottom = [p[0, 2], p[2, 2]].map { |l, r| g.add(g.mul(nu, l), g.mul(du, r)) }
          t = g.short(g.clamp(g.shr(g.add(g.add(g.mul(nv, top), g.mul(dv, bottom)), 1 << 47), 48)))
        else
          t = g.at(v, g.clamp(row, 0, h - 1), g.clamp(col, 0, w - 1))
        end
        [or_fill(g, inside, t, a["fill"])]
      end

      # Where a pixel comes from: (m0 x + m1 y + m2) / (m6 x + m7 y + m8) and (m3 x + m4 y + m5) / the same.
      def perspective(g, planes, a)
        m = a["matrix"].map { |k| Float(k) }
        sw, sh = a["sub"]
        h, w = planes[0].size
        xs, ys = arange(w).map { |i| (i << sw).to_f }, arange(h).map { |i| (i << sh).to_f }
        line = lambda do |k|
          here = ys.map { |y| xs.map { |x| m[k] * x + m[k + 1] * y + m[k + 2] } }
          [g.real_cols(xs.map { |x| m[k] * x }, h) + g.real_rows(ys.map { |y| m[k + 1] * y }, w) + m[k + 2], here]
        end
        under, n = line.(6)
        raise Error, "perspective: the horizon is in the frame" if under.lo <= 0 && 0 <= under.hi

        place = lambda do |k, sub|
          over, z = line.(k)
          z = z.zip(n).map { |zr, nr| zr.zip(nr).map { |p, q| v = 256 * p / q; v.finite? ? v.round(half: :even).to_f : v } }
          flat = z.flatten
          lo, hi = flat.min, flat.max
          raise Error, "perspective: a place too far away" unless -2**31 <= lo && lo <= hi && hi < 2**31

          p = over * 256 / under
          p = g.shr(g.short(([-p.lo, p.hi].max < 2**31 ? p : p.clip(lo, hi)).lrint), sub)
          [g.shr(p, 8), low(g, p, 8)]
        end
        (col, du), (row, dv) = place.(0, sw), place.(3, sh)
        planes.map do |v|
          if !a["cubic"].empty?
            table = a["cubic"].each_slice(4).to_a
            kx, ky = [du, dv].map { |d| (0...4).map { |i| g.table(table.map { |r| r[i] }, d) } }
            cols, rows = [[col, w], [row, h]].map { |p, size| (0...4).map { |i| g.clamp(g.add(p, i - 1), 0, size - 1) } }
            lines = rows.zip(ky).map do |r, k|
              terms = cols.zip(kx).map { |c, q| g.mul(g.at(v, r, c), q) }
              g.mul(terms.drop(1).reduce(terms[0]) { |s, t| g.add(s, t) }, k)
            end
            # 32 bits are enough, but the ranges do not tell
            t = lines.drop(1).reduce(g.long(lines[0])) { |s, l| g.add(s, g.long(l)) }
            g.short(g.clamp(g.shr(g.add(t, 1 << 21), 22)))
          else
            p = corners(g, v, row, col)
            top, bottom = [p[0, 2], p[2, 2]].map { |l, r| g.add(g.mul(l, 256), g.mul(g.sub(r, l), du)) }
            t = g.add(g.mul(top, 256), g.mul(g.sub(bottom, top), dv))
            g.clamp(g.shr(g.add(t, 1 << 15), 16))
          end
        end
      end

      # Of each plane: the pixels, how far to the right each comes from, and how far down, + 128.
      def displace(g, planes, a)
        a["fill"].each_with_index.map do |fill, i|
          v, dx, dy = planes[3 * i, 3]
          h, w = v.size
          x, y = [g.add(dx, g.cols(arange(w), h)), g.add(dy, g.rows(arange(h), w))] # + 128
          if %w[wrap mirror].include?(a["edge"])
            index = lambda do |p, n|
              at = (0...(n + 255)).map { |k| k - 128 }
              at = if a["edge"] == "wrap"
                     at.map { |k| k % n }
                   else
                     at.map { |k| k < 0 ? -k % n : k }.map { |k| k >= n ? n - k % n - 1 : k }
                   end
              g.table(at, p)
            end
            next g.at(v, index.(y, h), index.(x, w))
          end
          x, y = g.add(x, -128), g.add(y, -128)
          t = g.at(v, g.clamp(y, 0, h - 1), g.clamp(x, 0, w - 1))
          a["edge"] == "smear" ? t : or_fill(g, within(g, y, x, h, w), t, fill)
        end
      end

      # place: the angle, the centre, the scales of both axes and the frame's size; step: that of the plane.
      def vignette(g, planes, a)
        v = planes[0]
        angle, x0, y0, sx, sy, fw, fh = a["place"].map { |k| Float(k) }
        far = Math.hypot(fw / 2, fh / 2)
        xs, ys = [[v.w, a["step"][0], x0, sx], [v.h, a["step"][1], y0, sy]].map do |n, k, c, s|
          arange(n).map { |i| ((i * k - c) * s).truncate.abs.to_f }
        end
        rows, cols = ys.uniq.sort, xs.uniq.sort
        factors = rows.map do |y|
          cols.map do |x|
            d = Math.hypot(x, y) / far
            c = Math.cos(angle * d)
            k = d > 1 ? 0.0 : (c * c) * (c * c)
            f32(a["backward"] != 0 ? (k != 0 ? 1 / k : Float::INFINITY) : k)
          end
        end
        raise Error, "vignette: a pixel is divided by 0" unless factors.all? { |r| r.all? { |k| k.finite? && k <= 1e30 } }

        r_of, c_of = rows.each_with_index.to_h, cols.each_with_index.to_h
        k = g.real_plane(ys.map { |y| xs.map { |x| factors[r_of[y]][c_of[x]] } })
        # the sum of a float and an int is a float, and that of it and the dither's 0 a double
        return [(k * g.real(g.add(v, -127)) + 127).byte] if a["chroma"] != 0

        [(k * g.real(v)).byte]
      end

      # offset: [range, direction]; width: that of the frame.
      def deband(g, planes, a)
        h, w = planes[0].size
        far, turn = a["offset"]
        turn = f32(turn)
        sinf, cosf = libm_f("sinf"), libm_f("cosf")
        way_d = arange(h).map do |y|
          arange(w).map do |x|
            r = f32(sinf.call(f32(f32(x * f32(12.9898)) + f32(y * f32(78.233)))) * f32(43_758.545))
            r = f32(r - r.floor)
            way = turn < 0 ? f32(-turn) : f32(r * turn)
            dist = far < 0 ? -far : f32(r * f32(far)).truncate
            dist = f32(dist)
            [f32(cosf.call(way) * dist).truncate.clamp(-w, w), f32(sinf.call(way) * dist).truncate.clamp(-h, h)]
          end
        end
        dx, dy = [0, 1].map { |i| way_d.map { |r| r.map { |p| p[i] } } }
        dx, dy, x, y = [g.plane(dx), g.plane(dy), g.cols(arange(w), h), g.rows(arange(h), w)]
        cols, rows = [[x, dx, w], [y, dy, h]].map { |o, d, n| [g.add(o, d), g.sub(o, d)].map { |p| g.clamp(p, 0, n - 1) } }
        fresh = []
        fits = []
        planes.zip(a["threshold"]) do |v, thr|
          near = [[0, 0], [1, 0], [1, 1], [0, 1]].map { |i, j| g.at(v, rows[i], cols[j]) }
          mean = g.shr(near.drop(1).reduce(near[0]) { |s, t| g.add(s, t) }, 2)
          fresh << mean
          fits << all(g, *(a["blur"] != 0 ? [mean] : near).map { |p| g.where("Greater", distance(g, v, p), thr - 1, 0, 1) })
        end
        fits = [all(g, *fits)] * planes.size if a["coupling"] != 0
        fits.zip(fresh, planes).map { |f, n, v| g.where("Equal", f, 1, n, v) }
      end

      # vf_varblur.c: the mean of a square around each pixel, whose radius the second image says, between min and max.
      def varblur(g, planes, a)
        v, radius = planes
        h, w = v.size
        small, large = f32(f32(2 * f32(a["least"])) + 1), f32(f32(2 * f32(a["most"])) + 1)
        scale = f32(f32(large - small) / 255)
        exact = (0..255).map { |i| f32(small + f32([0.0, f32((2 * i + 1) - small)].max * scale)) }
        whole = exact.map(&:floor)
        part = exact.zip(whole).map { |e, n| f32(e - f32(n)) }

        sums = g.cumsum(g.cumsum(v, 3, before: true), 2, before: true) # of the pixels above and left of one, not with it

        x, y = g.cols(arange(w), h), g.rows(arange(h), w)
        right, under = g.cols(arange(w).reverse, h), g.rows(arange(h).reverse, w)

        mean = lambda do |r|
          left, rg, top, bottom = [x, right, y, under].map { |side| g.min(r, side) }
          x0, x1 = [g.clamp(g.sub(x, left), 0, w - 1), g.clamp(g.add(x, rg), 0, w - 1)]
          y0, y1 = [g.clamp(g.sub(y, top), 0, h - 1), g.clamp(g.add(y, bottom), 0, h - 1)]
          tl, tr, bl, br = [g.at(sums, y0, x0), g.at(sums, y0, x1), g.at(sums, y1, x0), g.at(sums, y1, x1)]
          area = g.mul(g.add(left, rg), g.add(top, bottom))
          area = g.clamp(area, 1, area.hi)
          total = g.clamp(g.sub(g.add(br, tl), g.add(bl, tr)), 0, sums.hi)
          g.over(total, area, 255)
        end

        r = g.table(whole, radius)
        one, two = [g.real(mean.(r)), g.real(mean.(g.add(r, 1)))]
        [(one + (two - one) * g.real_table(part, radius)).nearest]
      end

      # noise: what is added, from the row's own place on, and again from there after 4096 pixels.
      def noise(g, planes, a)
        v = planes[0]
        at = g.add(g.rows(arange(v.h).map { |y| a["shift"][y % 4096] }, v.w), g.cols(arange(v.w).map { |x| x % 4096 }, v.h))
        [g.clamp(g.add(v, g.table(a["noise"], at)))]
      end

      # The sums of n pixels from each of `first` on.
      def box(g, v, axis, first, n)
        size = v.size[axis - 2]
        sums = {}
        part, k = v, 1
        while k <= n
          sums[k] = part
          # at the end it has too much, which none reads
          part = g.add(part, g.pick(part, axis, arange(size).map { |i| [i + k, size - 1].min }))
          k *= 2
        end
        at, total = first, nil
        sums.keys.sort.reverse_each do |j|
          next if n & j == 0

          t = g.pick(sums[j], axis, at)
          total, at = [total ? g.add(total, t) : t, at.map { |i| [i + j, size - 1].min }]
        end
        total
      end

      DITHER = [[0x00, 0x60, 0x18, 0x78, 0x06, 0x66, 0x1E, 0x7E], [0x40, 0x20, 0x58, 0x38, 0x46, 0x26, 0x5E, 0x3E],
                [0x10, 0x70, 0x08, 0x68, 0x16, 0x76, 0x0E, 0x6E], [0x50, 0x30, 0x48, 0x28, 0x56, 0x36, 0x4E, 0x2E],
                [0x04, 0x64, 0x1C, 0x7C, 0x02, 0x62, 0x1A, 0x7A], [0x44, 0x24, 0x5C, 0x3C, 0x42, 0x22, 0x5A, 0x3A],
                [0x14, 0x74, 0x0C, 0x6C, 0x12, 0x72, 0x0A, 0x6A], [0x54, 0x34, 0x4C, 0x2C, 0x52, 0x32, 0x4A, 0x2A]].freeze

      # An image made of a small one again and again.
      def tiled(g, tile, h, w)
        g.pick(g.plane(tile.map { |r| arange(w).map { |x| r[x % r.size] } }), 2, arange(h).map { |y| y % tile.size })
      end

      # The mean of 2r x 2r pixels takes the place of a pixel that is near to it.
      def gradfun(g, planes, a)
        v, r, thresh = planes[0], a["radius"], a["threshold"]
        h, w = v.size
        return [v] if [h, w].min <= 2 * r
        raise Error, "gradfun: #{h} rows for the radius #{r}" if h == 2 * r + 1

        half = w / 2
        y = arange(h).map { |i| i < r ? r : i / 2 * 2 }
        y = minimum(y, (h - r - 2) / 2 * 2) # the last row for which there is a new mean
        x = arange(w).map { |i| [i / 2 - r / 2, 0].max }
        x = minimum(x.map { |i| i + 1 }, half - r)
        rows = box(g, v, 2, y.map { |i| i - r + 2 }, 2 * r)
        pairs = g.add(g.pick(rows, 3, arange(half).map { |i| i * 2 }), g.pick(rows, 3, arange(half).map { |i| i * 2 + 1 }))
        mean = box(g, pairs, 3, x, r)
        mean = g.shr(g.mul(mean, (1 << 21) / (r * r)), 16)
        pix = g.mul(v, 128)
        delta = g.sub(mean, pix)
        m = g.shr(g.mul(g.max(delta, g.mul(delta, -1)), thresh), 16)
        m = g.clamp(g.add(g.mul(m, -1), 127), 0, 127)
        # where m is not 0, delta is small enough for a product of 32 bits
        most = 127 * 65_536 / thresh + 1
        m = g.shr(g.mul(g.mul(m, m), g.clamp(delta, -most, most)), 14)
        dither = tiled(g, DITHER, h, w)
        [g.clamp(g.shr(g.add(g.add(pix, m), dither), 7))]
      end

      # A line for each pixel: the one by which the pixels around it go best to those of the last plane, the mean of all such lines.
      def guided(g, planes, a)
        v, ref = planes[0], planes[-1]
        n, r, eps = a["sub"], a["radius"], f32(a["eps"])
        small = ->(p) { g.pick(g.pick(p, 2, 0.step(p.h - 1, n).to_a), 3, 0.step(p.w - 1, n).to_a) }
        # The sum in the order in which ffmpeg makes it, for the floats are rounded each time.
        mean = lambda do |p|
          rows, cols = [p.h, p.w].map { |size| (-r..r).map { |d| arange(size).map { |i| (i + d).clamp(0, size - 1) } } }
          total = nil
          rows.each do |i|
            line = g.pick(p, 2, i)
            cols.each do |j|
              t = g.pick(line, 3, j)
              total = total ? total + t : t
            end
          end
          total / f32((2 * r + 1)**2)
        end
        i = g.real(small.(v)) / 255
        p = planes.size == 1 ? i : g.real(small.(ref)) / 255
        mi, mii = [mean.(i), mean.(i.square)]
        mp, mip = planes.size == 1 ? [mi, mii] : [mean.(p), mean.(i * p)]
        var, cov = [mii - mi.square, mip - mi * mp]
        slope = cov / (var + eps).max(eps / 2) # the maximum changes nothing: the variance is as good as positive
        base = mp - slope * mi
        slope, base = [slope, base].map do |q|
          g.pick(g.pick(mean.(q), 2, arange(v.h).map { |y| y / n }), 3, arange(v.w).map { |x| x / n })
        end
        [low(g, (slope * g.real(v) + base * 255).int, 8)]
      end

      { "rotate" => %w[turn width height bilinear fill], "shear" => %w[shear step bilinear fill],
        "lenscorrection" => %w[center k bilinear fill], "perspective" => %w[matrix sub cubic], "displace" => %w[edge fill],
        "vignette" => %w[place step backward chroma], "deband" => %w[threshold offset blur coupling], "varblur" => %w[least most],
        "noise" => %w[noise shift], "gradfun" => %w[radius threshold], "guided" => %w[radius sub eps] }.each do |name, attrs|
        Nodes.written(name, attrs) { |g, planes, a| WarpOps.public_send(name, g, planes, a) }
      end
    end
  end
end
