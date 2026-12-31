# frozen_string_literal: true
# Operators over time: those of scripts/vision_filters_time.py (and `field` of vision_filters.py) that filters/time.rb needs.
# Their inputs are the same plane of frames that come one after the other.
require "fiddle"
require_relative "options"

module UopGen
  module Vision
    module TimeOps
      module_function

      def f32(x) = Vision.f32(x)

      def arange(n) = (0...n).to_a

      def distance(g, a, b)
        d = g.sub(g.max(a, b), g.min(a, b))
        d.lo, d.hi = [d.lo, 0].max, [d.hi, 255].min
        d
      end

      # Rows and columns by their numbers ([-1]: all) of images one below the other.
      def pick(g, planes, a)
        v = planes.drop(1).reduce(planes[0]) { |s, p| g.stack(s, p) }
        [[2, a["rows"]], [3, a["cols"]]].each { |axis, index| v = g.pick(v, axis, index) unless index == [-1] }
        [v]
      end

      def field(g, planes, a)
        v = planes[0]
        [g.pick(v, 2, (a["type"] == "bottom" ? 1 : 0).step(v.h - 1, 2).to_a)]
      end

      def mean(g, planes, _a)
        [g.div(g.sum(planes.map { |v| [v, 1] }, planes.size / 2), planes.size)]
      end

      # The rows of an image, in which those from number `first` on, every other one, are made: parts are these from top to bottom.
      def lines_in(g, whole, parts, first)
        n = arange(whole.h)
        made = parts.drop(1).reduce(parts[0]) { |s, p| g.stack(s, p) }
        raise "lines" unless made.h == first.step(whole.h - 1, 2).size

        g.pick(g.stack(whole, made), 2, n.map { |i| i % 2 == first ? whole.h + i / 2 : i })
      end

      # The image with every other row from `made` on interpolated: lines.(rows, kind) for the rows next to each other of one kind.
      def by_kind(g, cur, made, kind, lines)
        rows = made.step(cur.h - 1, 2).to_a
        kinds = rows.map { |y| kind.(y) }
        parts = []
        i = 0
        while i < rows.size
          j = i
          j += 1 while j < rows.size && kinds[j] == kinds[i]
          parts << lines.(rows[i...j], kinds[i])
          i = j
        end
        parts.empty? ? cur : lines_in(g, cur, parts, made)
      end

      def yadif(g, planes, a)
        prev, cur, after = planes
        h, w = cur.size
        raise Error, "yadif: #{w}x#{h}" if h < 3 || w < 3

        prev2, next2 = a["second"] != 0 ? [cur, after] : [prev, cur]
        lines = lambda do |rows, spatial|
          up = rows.map { |r| r > 0 ? -1 : 1 }
          down = rows.map { |r| r + 1 < h ? 1 : -1 }
          at_rows = ->(v, d) { g.pick(v, 2, rows.zip(d).map(&:sum)) }
          above = ->(v) { at_rows.(v, up) }
          below = ->(v) { at_rows.(v, down) }
          c, e, p2, n2 = above.(cur), below.(cur), g.pick(prev2, 2, rows), g.pick(next2, 2, rows)
          d = g.shr(g.add(p2, n2), 1)
          near = [prev, after].map { |v| g.shr(g.add(distance(g, above.(v), c), distance(g, below.(v), e)), 1) }
          diff = g.max(g.max(g.shr(distance(g, p2, n2), 1), near[0]), near[1])
          pred = g.shr(g.add(c, e), 1)
          if w > 6
            x = (3...(w - 3)).to_a
            # Of the pixels in the direction j: their distance, and their mean.
            at = lambda do |j|
              a3, b3 = [[c, 1], [e, -1]].map { |v, s| [-1, 0, 1].map { |i| g.pick(v, 3, x.map { |k| k + s * j + i }) } }
              [g.sum(a3.zip(b3).map { |p, q| [distance(g, p, q), 1] }), g.shr(g.add(a3[1], b3[1]), 1)]
            end
            score, mid = at.(0)
            score = g.add(score, -1)
            [-1, 1].each do |j|
              (s1, p1), (s2, q2) = at.(j), at.(2 * j)
              q2, s2 = g.where("Greater", s1, s2, q2, p1), g.min(s1, s2)
              mid = g.where("Greater", score, s1, q2, mid)
              score = g.where("Greater", score, s1, s2, score)
            end
            pred = g.beside(g.pick(pred, 3, 0...3), mid, g.pick(pred, 3, (w - 3)...w))
          end
          if spatial
            b, f = [up, down].map do |k|
              two = k.map { |v| 2 * v }
              g.shr(g.add(at_rows.(prev2, two), at_rows.(next2, two)), 1)
            end
            de, dc, bc, fe = g.sub(d, e), g.sub(d, c), g.sub(b, c), g.sub(f, e)
            most = g.max(g.max(de, dc), g.min(bc, fe))
            least = g.min(g.min(de, dc), g.max(bc, fe))
            diff = g.max(g.max(diff, least), g.mul(most, -1))
          end
          g.clamp(g.max(g.min(pred, g.add(d, diff)), g.sub(d, diff)))
        end
        [by_kind(g, cur, a["made"], ->(y) { a["spatial"] != 0 && y != 1 && y + 2 != h }, lines)]
      end

      # As yadif. intra: of this frame alone, as at the ends of a video; "inner": but not where a row three away is missing.
      def bwdif(g, planes, a)
        prev, cur, after = planes
        h = cur.h
        prev2, next2 = a["second"] != 0 ? [cur, after] : [prev, cur]
        lines = lambda do |rows, kind|
          up = rows.map { |r| r > 0 ? -1 : 1 }
          down = rows.map { |r| r + 1 < h ? 1 : -1 }
          c = g.pick(cur, 2, rows.zip(up).map(&:sum))
          e = g.pick(cur, 2, rows.zip(down).map(&:sum))
          if kind == "intra"
            up3 = rows.map { |r| r > 2 ? -3 : 1 }
            down3 = rows.map { |r| r + 3 < h ? 3 : -1 }
            far = g.add(g.pick(cur, 2, rows.zip(up3).map(&:sum)), g.pick(cur, 2, rows.zip(down3).map(&:sum)))
            next g.clamp(g.shr(g.sum([[g.add(c, e), 5077], [far, -981]]), 13))
          end
          p2, n2 = g.pick(prev2, 2, rows), g.pick(next2, 2, rows)
          both = g.add(p2, n2)
          d = g.shr(both, 1)
          old = distance(g, p2, n2)
          near = [prev, after].map do |v|
            g.shr(g.add(distance(g, g.pick(v, 2, rows.zip(up).map(&:sum)), c),
                        distance(g, g.pick(v, 2, rows.zip(down).map(&:sum)), e)), 1)
          end
          still = g.max(g.max(g.shr(old, 1), near[0]), near[1])
          diff = still
          two = ->(k) { [-1, 1].map { |s| g.add(g.pick(prev2, 2, rows.map { |r| r + s * k }), g.pick(next2, 2, rows.map { |r| r + s * k })) } }
          if kind != "edge"
            b, f = two.(2).zip([c, e]).map { |v, q| g.sub(g.shr(v, 1), q) }
            dc, de = g.sub(d, c), g.sub(d, e)
            most, least = [g.max(g.max(de, dc), g.min(b, f)), g.min(g.min(de, dc), g.max(b, f))]
            diff = g.max(g.max(diff, least), g.mul(most, -1))
          end
          if kind == "line"
            far = g.add(g.pick(cur, 2, rows.map { |r| r - 3 }), g.pick(cur, 2, rows.map { |r| r + 3 }))
            x = two.(2)
            x = g.add(*x)
            y = two.(4)
            y = g.add(*y)
            high = g.shr(g.sum([[both, 5570], [x, -3801], [y, 1016]]), 2)
            flat = g.add(c, e)
            test = distance(g, c, e)
            yes = g.shr(g.add(high, g.sum([[flat, 4309], [far, -213]])), 13)
            no = g.shr(g.sum([[flat, 5077], [far, -981]]), 13)
            r = g.where("Greater", test, old, yes, no)
          else
            r = g.shr(g.add(c, e), 1)
          end
          r = g.clamp(g.max(g.min(r, g.add(d, diff)), g.sub(d, diff)))
          g.where("Equal", still, 0, d, r)
        end
        kind = lambda do |y|
          return "intra" if a["intra"] == "all" || (a["intra"] == "inner" && y >= 3 && y < h - 3)
          return y < 2 || y + 3 > h ? "edge" : "checked" if y < 4 || y + 5 > h

          "line"
        end
        [by_kind(g, cur, a["made"], kind, lines)]
      end

      # This frame, and the one that the other field is taken from.
      def w3fdif(g, planes, a)
        cur, other = planes
        rows = a["made"].step(cur.h - 1, 2).to_a
        low, high = a["complex"] != 0 ? [[-852, 17_236, 17_236, -852], [1016, -3801, 5570, -3801, 1016]] : [[16_384, 16_384], [-2048, 4096, -2048]]
        part = lambda do |v, weights|
          at = rows.map do |r|
            weights.size.times.map do |k|
              i = r + 1 + 2 * k - weights.size
              i = i % 2 if i < 0
              i >= cur.h ? cur.h - 1 - (cur.h - 1 - i) % 2 : i
            end
          end
          g.fir(v, 2, at, rows.map { weights })
        end
        return [cur] if rows.empty?

        s = g.add(g.add(part.(cur, low), part.(cur, high)), part.(other, high))
        [lines_in(g, cur, [g.shr(g.clamp(s, 0, 255 << 15), 15)], a["made"])]
      end

      # The frame before and this one.
      def kerndeint(g, planes, a)
        prev, cur = planes
        h, m = cur.h, a["made"]
        raise Error, "kerndeint: a plane of #{h} rows" if h < 10 || h % 2 != 0

        rows = (4 + m).step(h - 6 + m, 2).to_a
        p, c = [prev, cur].map { |v| (-2..2).to_h { |k| [k, g.pick(v, 2, rows.map { |r| r + k })] } }
        s = [[c[-1], 8], [c[1], 8]] + (a["alone"] != 0 ? [] : [[p[0], 2], [p[-2], -1], [p[2], -1]])
        s += [[c[0], 2], [c[-2], -1], [c[2], -1]] if a["two_way"] != 0
        r = a["color"] < 0 ? g.clamp(g.shr(g.sum(s), 4), *a["range"]) : g.flat(rows.size, cur.w, a["color"])
        if a["all"] == 0
          moved = g.max(g.max(distance(g, p[-1], c[-1]), distance(g, p[0], c[0])), distance(g, p[1], c[1]))
          r = g.where("Greater", moved, a["threshold"], r, c[0])
        end
        # the first two and the last two of these rows are those next to them
        out = arange(h).map { |n| n % 2 == m ? n + 1 - 2 * m : n }
        rows.each_with_index { |y, i| out[y] = h + i }
        [g.pick(g.stack(cur, r), 2, out)]
      end

      # The frames around the one in the middle, in the order of time.
      def amplify(g, planes, a)
        mid = g.real(planes[planes.size / 2])
        total = g.real(g.sum(planes.map { |v| [v, 1] }))
        d = mid - total * f32(1.0 / planes.size)
        size = d.max(d * -1)
        more = (d * a["factor"]).clip(-a["low"], a["high"])
        r = (mid + more).nearest
        r = g.above(size, a["tolerance"], r, planes[planes.size / 2])
        [g.above(a["threshold"], size, r, planes[planes.size / 2])]
      end

      # A plane, and the number of its frame as four bytes, the least first.
      def fade(g, planes, a)
        v, number = planes
        n = nil
        4.times do |i|
          byte = g.mul(g.long(g.pick(number, 3, [i])), 1 << (8 * i))
          n = n ? g.add(n, byte) : byte
        end
        n = g.clamp(n, 0, a["done"])
        f = g.clamp(g.div(g.mul(g.add(g.mul(n, a["step"]), -a["base"]), a["per"]), a["over"]), 0, 65_535)
        inner = g.where("Greater", n, a["first"] - 1, f, 0)
        f = g.where("Greater", n, a["done"] - 1, 65_535, inner)
        f = g.short(f)
        f = g.add(g.mul(f, -1), 65_535) if a["turn"] != 0
        f = g.pick(g.pick(f, 2, [0] * v.h), 3, [0] * v.w)
        c = a["colour"]
        made = g.clamp(g.shr(g.add(g.mul(g.add(v, -c), f), c * 65_536 + a["half"]), 16))
        [g.where("Equal", f, 65_535, v, made)]
      end

      # The luma of this frame and of those after it.
      def deflicker(g, planes, a)
        h, w = planes[0].size
        n = planes.size
        sums = planes.map { |p| g.pick(g.pick(g.cumsum(g.cumsum(p, 3), 2), 2, [h - 1]), 3, [w - 1]) }
        first = g.real(g.max(sums[0], g.flat(1, 1, 1))) / (w * h)
        level = sums.map { |s| g.real(s) / (w * h) }
        least = nil
        if a["mode"] == "hm"
          least = sums.drop(1).reduce(sums[0]) { |s, t| g.min(s, t) }
          level = sums.map { |s| g.real(g.max(s, g.flat(1, 1, 1))) / (w * h) }
          level = level.map { |v| (v * 0 + 1) / v }
        elsif a["mode"] == "qm"
          level = level.map(&:square)
        end
        total = level.drop(1).reduce(level[0]) { |s, v| s + v }
        if a["mode"] == "hm"
          x = g.real(least)
          total = g.real_above(x, 0.5, (total * 0 + n) / total, 0)
        else
          total = total / n
          total = total.sqrt if a["mode"] == "qm"
        end
        f = g.pick(g.pick(total / first, 2, [0] * h), 3, [0] * w)
        [(g.real(planes[0]) * f).byte]
      end

      # The frames around the one in the middle, in the order of time.
      def atadenoise(g, planes, a)
        r = planes.size / 2
        cur = planes[r]
        one = g.flat(cur.h, cur.w, 1)
        count, total = one, cur
        before, behind = [one, cur, nil], [one, cur, nil]
        # Whether it goes on past v, a number that is 1 or 0, with what `side` has seen.
        step = lambda do |on, side, v|
          d = distance(g, cur, v)
          side[2] = side[2] ? g.add(side[2], d) : d
          on = g.where("Greater", d, a["thresholds"][0], 0, on)
          g.where("Greater", side[2], a["thresholds"][1], 0, on)
        end
        use = lambda do |on, v|
          count, total = [g.add(count, on), g.add(total, g.mul(v, on))]
        end
        pairs = (0...r).map { |i| [planes[r - 1 - i], planes[r + 1 + i]] }
        if a["serial"] != 0
          [before, behind].each_with_index do |own, side|
            on = one
            pairs.each do |p|
              on = step.(on, own, p[side])
              use.(on, p[side])
            end
          end
        else
          on = one
          pairs.each do |p|
            [before, behind].zip(p).each do |own, v|
              on = step.(on, own, v)
              use.(on, v)
            end
          end
        end
        # below 2^16 the quotient of floats is no less than the next whole number only if it is that
        x = g.real(g.add(total, g.shr(count, 1)))
        [(x / g.real(count)).byte]
      end

      # vf_tmidequalizer.c: the frames around the one in the middle, in the order of time.
      def tmidequalizer(g, planes, a)
        r = planes.size / 2
        cur = planes[r]
        sums = planes.map { |p| g.cumsum(g.counts(p, 256), 3) }
        sums.each { |s| s.lo, s.hi = 0, cur.h * cur.w }
        values = g.cols(arange(256), 1)
        total, weight = g.real(values), 1.0
        (sums[0...r] + sums[(r + 1)..]).each_with_index do |other, j|
          at = g.cols([0] * 256, 1) # how many values of `other` have fewer pixels up to them: up to 255
          [128, 64, 32, 16, 8, 4, 2, 1].each do |step|
            x = g.taken(other, g.add(at, step - 1))
            y = g.add(at, step)
            at = g.where("Greater", sums[r], x, y, at)
          end
          k = f32(a["kernel"][j % r])
          weight = f32(weight + k)
          total += g.real(at) * k
        end
        table = (total / weight).lrint
        table.lo, table.hi = [table.lo, 0].max, [table.hi, 255].min
        [g.taken(table, cur)]
      end

      # tinterlace's, of every other row from `first` on: linear, or complex.
      def lowpass(g, planes, a)
        v, far = planes[0], a["complex"]
        rows = a["first"].step(v.h - 1, 2).to_a
        n = rows.size
        up = (0...n).map { |i| i <= far ? 0 : -1 }
        down = (0...n).map { |i| i > far && n - i <= 1 + far ? 0 : 1 }
        up, down = [up.map { |_| 0 }, down.map { |_| 0 }] if v.h <= 1
        at = ->(d) { g.pick(v, 2, rows.zip(d).map { |r, k| (r + k).clamp(0, v.h - 1) }) }
        c = at.([0] * n)
        near = g.add(at.(up), at.(down))
        return [g.shr(g.sum([[c, 2], [near, 1]], 1), 2)] if far == 0

        x = at.(up.map { |k| 2 * k })
        y = at.(down.map { |k| 2 * k })
        r = g.clamp(g.shr(g.sum([[c, 6], [near, 2], [x, -1], [y, -1]], 4), 3))
        a2 = g.mul(c, 2)
        yes = g.max(r, c)
        no = g.min(r, c)
        [g.where("Greater", near, a2, yes, no)]
      end

      # vf_lagfun.c keeps for each pixel the float32 v = max(p, v * decay). [m and x -> v rounded; m and x -> the least byte that
      # takes its place in the next frame], for m from 0 to the last whose values are not all of that kind.
      def lagfun_table(decay)
        d = f32(decay)
        rows = [arange(256).map(&:to_f)]
        rows << rows[-1].map { |v| f32(v * d) } while d != 1 && f32(rows[-1][255] * d) > 0.5 && rows.size <= 4096
        [rows.map { |r| r.map { |v| v.round(half: :even) } },
         rows.map { |r| r.map { |v| a = f32(v * d); a > 0.5 ? a.ceil : 0 } }]
      end

      # A plane, then for each of its pixels: the byte that v was made of, and how many frames ago, in one or two bytes.
      def lagfun(g, planes, a)
        p, x, *age = planes
        made, least = lagfun_table(a["decay"])
        ages = made.size
        need = (ages > 1 ? 1 : 0) + (ages > 256 ? 1 : 0)
        raise Error, "lagfun: #{age.size} planes of ages for #{ages} ages" if age.size != need

        if ages == 1 # decay 1: the greatest so far. decay near 0: the pixel itself
          kept = g.where("Greater", p, g.add(g.table(least[0], x), -1), p, x)
          return [kept, kept]
        end
        m = age.size == 1 ? age[0] : g.add(age[0], g.mul(age[1], 256))
        m = g.clamp(m, 0, ages - 1)
        threshold = g.add(g.table(least.flatten, g.add(g.mul(m, 256), x)), -1)
        x = g.where("Greater", p, threshold, p, x)
        more = g.clamp(g.add(m, 1), 0, ages - 1)
        m = g.where("Greater", p, threshold, 0, more)
        out = g.table(made.flatten, g.add(g.mul(m, 256), x))
        return [out, x, m] if age.size == 1

        high = g.shr(m, 8)
        [out, x, g.clamp(g.sub(m, g.mul(high, 256))), high]
      end

      # The mean difference of two frames' lumas, in percent.
      def mafd(g, u, v, h, w)
        sad = g.pick(g.pick(g.cumsum(g.cumsum(distance(g, u, v), 3), 2), 2, [h - 1]), 3, [w - 1])
        g.real(sad, :float64) * 100.0 / (w * h).to_f / 256.0
      end

      def scene_score(g, now, before, like)
        down = now - before
        score = now.min(down.max(before - now)).to(:float32).to(:float64)
        g.pick(g.pick(score, 2, [0] * like.h), 3, [0] * like.w)
      end

      # vf_framerate.c: this plane of two frames, mixed by factor / 128.
      def framerate(g, planes, a)
        x, y = planes[0, 2]
        mixed = g.shr(g.sum([[x, 128 - a["factor"]], [y, a["factor"]]], 64), 7)
        return [mixed] if planes.size == 2

        h, w = planes[2].size
        now = mafd(g, planes[2], planes[3], h, w)
        before = mafd(g, planes[4], planes[5], h, w)
        score = scene_score(g, now, before, x)
        [g.above(a["scene"].to_f, score, mixed, a["factor"] > 64 ? y : x)]
      end

      # vf_minterpolate.c, mi_mode=blend: this plane of two frames, mixed by alpha / 1024.
      def minterpolate(g, planes, a)
        x, y = planes[0, 2]
        mixed = g.shr(g.sum([[x, 1024 - a["alpha"]], [y, a["alpha"]]], 512), 10)
        return [mixed] if planes.size == 2

        h, w = planes[2].size
        before = mafd(g, planes[2], planes[3], h, w)
        now = mafd(g, planes[3], planes[4], h, w)
        score = scene_score(g, now, before, x)
        [g.above(a["threshold"].to_f, score, mixed, a["alpha"] > 512 ? y : x)]
      end

      { "lagfun" => %w[decay], "framerate" => %w[factor scene], "minterpolate" => %w[alpha threshold], "pick" => %w[rows cols], "field" => %w[type], "mean" => [], "yadif" => %w[made second spatial],
        "bwdif" => %w[made second intra], "w3fdif" => %w[made complex],
        "kerndeint" => %w[made threshold two_way all alone range color], "amplify" => %w[factor threshold tolerance low high],
        "fade" => %w[first done step base per over turn colour half], "deflicker" => %w[mode], "atadenoise" => %w[thresholds serial],
        "tmidequalizer" => %w[kernel], "lowpass" => %w[first complex] }.each do |name, attrs|
        Nodes.written(name, attrs) { |g, planes, a| TimeOps.public_send(name, g, planes, a) }
      end
    end
  end
end
