# frozen_string_literal: true
# dotcrawl, rainbows, fieldmatch, photosensitivity, signalstats, remap and backgroundkey of scripts/vision_filters_time.py in Ruby,
# making the same nodes in the same order.
require_relative "options"
require_relative "places"
require_relative "several" # Ops.distance

module UopGen
  module Vision
    module Ops
      module Content
        module_function

        def over(g, x, y) = g.where("Greater", x, y, 1, 0)
        def below(g, x, k) = g.where("Greater", x, k - 1, 0, 1)

        # The mean with the one of the two that is nearer, where `near` (a number that is 1 or 0) says so.
        def mean_of_near(g, cur, before, after, near)
          first = g.where("Greater", Ops.distance(g, cur, after), Ops.distance(g, cur, before), before, after)
          g.where("Equal", near, 0, cur, g.shr(g.add(g.add(cur, first), 1), 1))
        end

        # The two frames before, this one, the two next ones.
        def dotcrawl(g, planes, a)
          v = planes[2]
          return [v] if v.size.min < 3

          rows = (1...(v.h - 1)).to_a
          cols = (1...(v.w - 1)).to_a
          p0, p1, cur, p3, p4 = planes.map { |p| g.pick(g.pick(p, 2, rows), 3, cols) }
          bent = lambda do |axis|
            x, b = [-1, 1].map do |k|
              g.pick(g.pick(v, 2, rows.map { |r| r + (axis == 2 ? k : 0) }), 3, cols.map { |c| c + (axis == 3 ? k : 0) })
            end
            s = g.sum([[x, 1], [b, 1], [cur, -2]])
            g.max(s, g.mul(s, -1))
          end
          near = g.where("Greater", g.max(bent.(2), bent.(3)), a["spatial"], 1, 0)
          still = g.max(g.max(Ops.distance(g, cur, p0), Ops.distance(g, cur, p4)), Ops.distance(g, p1, p3))
          near = g.where("Greater", still, a["temporal"], 0, near)
          [Ops.overlay(g, [v, mean_of_near(g, cur, p1, p3, near)], 1, 1)]
        end

        def rainbows(g, planes, a)
          p0, p1, cur, p3, p4 = planes
          still = g.max(g.max(Ops.distance(g, cur, p0), Ops.distance(g, cur, p4)), Ops.distance(g, p1, p3))
          near = g.where("Greater", g.min(Ops.distance(g, cur, p1), Ops.distance(g, cur, p3)), a["least"], 1, 0)
          [mean_of_near(g, cur, p1, p3, g.where("Greater", still, a["temporal"], 0, near))]
        end

        # vf_fieldmatch.c, combmatch=none: the planes of the frame before, this one and the next.
        def fieldmatch(g, planes, a)
          prev = planes[0, 3]
          cur = planes[3, 3]
          after = planes[6..]
          field = a["field"]
          other = a["other"] != 0 ? after : prev
          base = 2 - field
          totals = [nil] * 6 # pc, pm, pml, nc, nm, nml
          bit = ->(x, k) { g.where("Greater", x, k, g.flat(x.h, x.w, 1), 0) }
          shifted = ->(v, k) { g.pick(v, 3, (0...v.w).map { |x| (x + k).clamp(0, v.w - 1) }) }
          inside = ->(v, k) { g.mul(v, g.cols((0...v.w).map { |x| x + k >= 0 && x + k < v.w ? 1 : 0 }, v.h)) }

          a["planes"].times do |p|
            h, w = cur[p].size
            ys = 2.step(h - 3, 2).to_a
            n = ys.size
            next if n == 0

            hsub = a["shifts"][2 * p]
            start = field != 1 ? base : base + 2
            rows = (0...(h / 2)).map { |i| start - 2 + 2 * i }
            d = Ops.distance(g, g.pick(cur[p], 2, rows), g.pick(other[p], 2, rows))
            apart_by = (a["width"] >> (p > 0 ? 1 : 0)) + 15 & -16
            if w > apart_by
              below = g.pick(g.pick(d, 2, (0...rows.size).map { |i| [i + 1, rows.size - 1].min }), 3, 0...(w - apart_by))
              last = g.rows((0...rows.size).map { |i| i == rows.size - 1 ? 1 : 0 }, w - apart_by)
              d = g.beside(g.pick(d, 3, 0...apart_by), g.where("Greater", last, 0, g.pick(d, 3, apart_by...w), below))
            end
            at = ->(k) { g.pick(d, 2, (0...n).map { |i| (i + 1 + k).clamp(0, rows.size - 1) }) }
            near = [at.(-1), at.(0), at.(1)]
            mid = near[1]
            three = near.map { |v| bit.(v, 3) }
            strong = near.map { |v| bit.(v, 19) }
            around = lambda do |masks|
              col = g.add(g.add(masks[0], masks[1]), masks[2])
              g.sum([[col, 1], [shifted.(col, -1), 1], [shifted.(col, 1), 1]])
            end
            first = g.mul(bit.(mid, 3), bit.(around.(three), 1))
            count = around.(strong)
            masked = [[-2, g.rows((0...n).map { |i| i != 0 ? 1 : 0 }, w)], [-1, nil], [1, nil],
                      [2, g.rows(ys.map { |y| y != h - 4 ? 1 : 0 }, w)]]
            upper2, upper, lower, lower2 = masked.map do |k, mask|
              b = bit.(at.(k), 19)
              b = g.mul(b, mask) if mask
              seen = b
              [-4, -3, -2, -1, 1, 2, 3, 4].each { |dx| seen = g.max(seen, inside.(shifted.(b, dx), dx)) }
              seen
            end
            both = g.max(g.mul(upper, g.max(lower, upper2)), g.mul(lower, g.max(upper, lower2)))
            u3, l3 = [0, 2].map { |i| g.max(strong[i], g.max(shifted.(strong[i], -1), shifted.(strong[i], 1))) }
            strongest = g.mul(g.mul(first, bit.(mid, 19)), bit.(count, 3))
            second = g.mul(strongest, g.max(g.mul(u3, l3), both))
            third = g.mul(g.mul(strongest, g.sub(g.flat(n, w, 1), g.max(g.mul(u3, l3), both))), bit.(count, 5))
            columns = (0...w).map { |x| x >= 1 && x < w - 1 ? 1 : 0 }
            maps = [first, second, third].map { |m| g.mul(m, g.cols(columns, n)) }
            zero = g.flat(1, w, 0)
            ends = ->(m) { field == 1 ? g.stack(zero, m) : g.stack(m, zero) }
            any_of = maps.map do |m|
              v = ends.(m)
              g.max(g.pick(v, 2, 0...n), g.pick(v, 2, 1...(n + 1)))
            end
            startx = p > 0 ? 8 >> hsub : 8
            y0, y1 = [a["y0"], a["y1"]].map { |v| p > 0 ? v >> a["shifts"][2 * p + 1] : v }
            area_rows = ys.map { |y| y0 == y1 || y < y0 || y > y1 }
            area_cols = (0...w).map { |x| x >= startx && x < w - startx }
            any_rows = area_cols.any? ? area_rows.map { |r| r ? 1 : 0 } : [0] * n
            any_cols = area_rows.any? ? area_cols.map { |c| c ? 1 : 0 } : [0] * w
            any_of = any_of.map { |m| g.mul(m, g.where("Greater", g.rows(any_rows, w), 0, g.cols(any_cols, n), 0)) }

            row = ->(src, first_row) { g.pick(src, 2, (0...n).map { |j| first_row + 2 * j }) }
            here = g.sum([[row.(cur[p], base - 1), 1], [row.(cur[p], base + 1), 4], [row.(cur[p], base + 3), 1]])
            [[0, cur[p]], [3, other[p]]].each do |side, src|
              far = Ops.distance(g, g.mul(g.add(row.(src, base), row.(src, base + 2)), 3), here)
              any_of.zip([23, 42, 42]).each_with_index do |(m, limit), k|
                term = g.mul(g.where("Greater", far, limit, far, 0), m)
                per_row = g.pick(g.cumsum(term, 3), 3, [w - 1])
                total = g.long(g.pick(g.cumsum(per_row, 2), 2, [n - 1]))
                totals[side + k] = totals[side + k].nil? ? total : g.add(totals[side + k], total)
              end
            end
          end
          totals = [g.long(g.flat(1, 1, 0))] * 6 if totals[0].nil?
          pc, pm, pml, nc, nm, nml = totals

          # flags are images of one pixel that are 0 or 1: a product is "and", the greater of two is "or"
          atleast = ->(x, v) { over(g, x, v - 1) }
          under = ->(x, v) { g.where("Greater", x, v - 1, 0, 1) }
          weak = g.mul(g.mul(under.(pm, 500), under.(nm, 500)),
                       g.mul(g.max(atleast.(pml, 500), atleast.(nml, 500)), over(g, g.max(pml, nml), g.mul(g.min(pml, nml), 3))))
          pm, nm = g.where("Greater", weak, 0, pml, pm), g.where("Greater", weak, 0, nml, nm)
          norm1, norm2, mtn1, mtn2 = [pc, nc, pm, nm].map { |v| g.long((g.real(v) / 6.0 + 0.5).int) }
          most = g.max(mtn1, mtn2)
          norms = g.max(norm1, norm2)
          ratio = ->(x, y) { g.real(x) / g.real(g.max(y, g.long(g.flat(1, 1, 1)))) }
          c2 = ratio.(most, g.min(mtn1, mtn2))
          mr = ratio.(most, norms)
          c1 = ratio.(norms, g.min(norm1, norm2))
          apart = ->(k, j) { g.max(over(g, g.mul(mtn2, j), g.mul(mtn1, k)), over(g, g.mul(mtn1, j), g.mul(mtn2, k))) }
          either = ->(v) { g.max(atleast.(mtn1, v), atleast.(mtn2, v)) }
          moved = g.mul(either.(500), apart.(2, 1))
          [[1000, 3, 2], [2000, 5, 4]].each { |v, k, j| moved = g.max(moved, g.mul(either.(v), apart.(k, j))) }
          moved = g.max(moved, g.mul(either.(4000), g.above(c2, c1, 1, 0)))
          small = g.above(mr.to(:float64), 0.005, 1, 0)
          moved = g.max(moved, g.mul(g.mul(small, atleast.(most, 151)), apart.(2, 1)))
          weave = g.where("Greater", moved, 0, over(g, mtn1, mtn2), over(g, norm1, norm2))
          cur.each_with_index.map do |v, p|
            mine = g.rows((0...v.h).map { |y| y % 2 == field ? 1 : 0 }, v.w)
            spread = g.pick(g.pick(weave, 2, [0] * v.h), 3, [0] * v.w)
            g.clamp(g.where("Greater", g.mul(spread, mine), 0, other[p], v))
          end
        end

        # The sums along this axis of every skip-th pixel of each of the n-th parts of it.
        def cells(g, v, n, axis, skip)
          size = v.size[axis - 2]
          ends = (0..n).map { |k| size * k / n }
          mask = [0] * size
          ends.each_cons(2) { |a, b| a.step(b - 1, skip) { |i| mask[i] = 1 } }
          v = g.mul(v, axis == 3 ? g.cols(mask, v.h) : g.rows(mask, v.w)) if skip > 1
          sums = g.cumsum(v, axis)
          upto = lambda do |places|
            got = g.pick(sums, axis, places.map { |x| [x - 1, 0].max })
            next got if places.all? { |x| x != 0 }

            some = places.map { |x| x > 0 ? 1 : 0 }
            g.mul(got, axis == 3 ? g.cols(some, got.h) : g.rows(some, got.w))
          end
          [g.sub(upto.(ends[1..]), upto.(ends[0...-1])), ends.each_cons(2).map { |a, b| a.step(b - 1, skip).count }]
        end

        # vf_photosensitivity.c: of each cell of 8x8 the mean of the pixels that it looks at.
        def grid(g, v, skip)
          sums, across = cells(g, v, 8, 3, skip)
          sums, down = cells(g, sums, 8, 2, skip)
          area = g.plane(down.map { |d| across.map { |c| [d * c, 1].max } })
          g.over(g.clamp(sums, 0, sums.hi), area, 255)
        end

        # The sum of an image, as one pixel.
        def whole(g, v) = g.pick(g.pick(g.cumsum(g.cumsum(v, 3), 2), 2, [v.h - 1]), 3, [v.w - 1])

        def photosensitivity(g, planes, a)
          new = planes[0, 3]
          last = planes[3, 3]
          low, high, seen = planes[6..]
          n = a["frames"]
          skip = a["skip"]
          grids = new.map { |v| grid(g, v, skip) }
          old = last.map { |v| grid(g, v, skip) }
          change = lambda do |these|
            total = nil
            these.zip(old).each do |x, y|
              d = g.sub(x, y)
              d = whole(g, g.max(d, g.mul(d, -1)))
              total = total.nil? ? d : g.add(total, d)
            end
            total
          end
          this = change.(grids)
          ages = g.cols((1...n).to_a, 1)
          parts = [low, high].map do |byte|
            s = g.pick(g.cumsum(g.mul(byte, ages), 3), 3, [n - 2])
            s.lo = 0
            s.hi = [s.hi, (byte.equal?(high) ? 191 : 255) * n * (n - 1) / 2].min
            s
          end
          current = g.div(g.add(g.mul(parts[1], 256), parts[0]), n)
          threshold = a["threshold"]
          made = new
          kept = this
          if a["bypass"] == 0
            taken = g.where("Greater", g.add(current, this), threshold - 1, g.where("Greater", seen, 0, 0, 1), 1)
            over = g.add(g.mul(current, -1), threshold)
            part = (g.real(over) / g.real(this).max(1.0)).max(0.0).min(1.0) * 256.0
            mix = part.int
            mix.lo = 0
            mix.hi = 256
            mix = g.where("Greater", taken, 0, 256, mix)
            h, w = new[0].size
            by = g.pick(g.pick(mix, 2, [0] * h), 3, [0] * w)
            made = new.zip(last).map { |x, y| g.shr(g.add(g.mul(y, g.add(g.mul(by, -1), 256)), g.mul(x, by)), 8) }
            made = made.map { |v| g.clamp(v) }
            kept = g.where("Greater", taken, 0, this, change.(made.map { |v| grid(g, v, skip) }))
          end
          kept = g.clamp(kept, 0, 48_960)
          halves = [g.sub(kept, g.mul(g.shr(kept, 8), 256)), g.shr(kept, 8)]
          bytes = halves.map { |v| g.clamp(v) }
          shifted = [low, high].zip(bytes).map { |was, now| n > 2 ? g.beside(g.pick(was, 3, 1...(n - 1)), now) : now }
          [*made, *made, *shifted, g.flat(1, 1, 1)]
        end

        def signalstats(g, planes, a)
          luma, u, v = planes
          sw, sh = a["shift"]
          h, w = luma.size
          g.flat(h, w, 1)
          no = g.flat(h, w, 0)
          above = ->(x, k) { g.where("Greater", x, k, 1, 0) }
          if a["check"] == 2
            back = [(0...w).map { |c| c >> sw }, (0...h).map { |r| r >> sh }]
            found = g.max(below(g, luma, 16), above.(luma, 235))
            [u, v].each do |c|
              full = g.pick(g.pick(c, 2, back[1]), 3, back[0])
              found = g.max(found, g.max(below(g, full, 16), above.(full, 240)))
            end
          elsif a["check"] == 0
            found = no
            if h >= 3 && w >= 3
              outlier = lambda do |j|
                up = g.pick(luma, 2, (0...h).map { |r| [r - j, 0].max })
                down = g.pick(luma, 2, (0...h).map { |r| [r + j, h - 1].min })
                d = [[up, luma], [down, luma], [down, up]].map { |x, y| g.sub(x, y) }
                d = d.map { |x| g.max(x, g.mul(x, -1)) }
                one = above.(g.sub(g.shr(g.add(d[0], d[1]), 1), d[2]), 4)
                three = one
                [-1, 1].each { |dx| three = g.mul(three, g.pick(one, 3, (0...w).map { |c| (c + dx).clamp(0, w - 1) })) }
                three
              end
              near = g.rows((0...h).map { |r| r >= 1 && r < h - 1 ? 1 : 0 }, w)
              two = g.rows((0...h).map { |r| r >= 2 && r < h - 2 ? 1 : 0 }, w)
              found = g.where("Greater", two, 0, g.mul(outlier.(1), outlier.(2)), outlier.(1))
              found = g.mul(g.mul(found, near), g.cols((0...w).map { |c| c >= 1 && c < w - 1 ? 1 : 0 }, h))
            end
          else
            found = no
            if h > 4
              d = g.sub(g.pick(luma, 2, (0...h).map { |r| [r - 4, 0].max }), luma)
              total = g.pick(g.cumsum(g.max(d, g.mul(d, -1)), 3), 3, [w - 1])
              line = g.mul(below(g, total, w), g.rows((0...h).map { |r| r >= 4 ? 1 : 0 }, 1))
              found = g.pick(line, 3, [0] * w)
            end
          end
          found = g.clamp(found, 0, 1)
          colour = a["colour"]
          out = [g.where("Greater", found, 0, colour[0], luma)]
          ch, cw = u.size
          least = found
          if sh != 0
            rows = (0...(1 << sh)).map { |k| g.pick(least, 2, (0...ch).map { |r| [(r << sh) + k, h - 1].min }) }
            least = g.max(rows[0], rows[1])
          end
          if sw != 0
            cols = (0...(1 << sw)).map { |k| g.pick(least, 3, (0...cw).map { |c| [(c << sw) + k, w - 1].min }) }
            least = g.max(cols[0], cols[1])
          end
          [*out, *[[1, u], [2, v]].map { |p, x| g.where("Greater", least, 0, colour[p], x) }]
        end

        # The planes of the source, then the x and the y map, with two bytes a pixel, the low one first.
        def remap(g, planes, a)
          *source, xs, ys = planes
          x, y = [xs, ys].map { |m| g.add(g.mul(g.pick(m, 3, 1.step(m.w - 1, 2).to_a), 256), g.pick(m, 3, 0.step(m.w - 1, 2).to_a)) }
          h, w = source[0].size
          index = g.add(g.mul(g.clamp(y, 0, h - 1), w), g.clamp(x, 0, w - 1))
          source.zip(a["fill"]).map do |p, value|
            got = g.taken(p, index)
            g.where("Greater", x, w - 1, value, g.where("Greater", y, h - 1, value, got))
          end
        end

        # Y, U and V, the three of the background, and whether there is one.
        def backgroundkey(g, planes, a)
          new = planes[0, 3]
          old = planes[3, 3]
          seen = planes[6]
          sw, sh = a["shift"]
          h, w = new[0].size
          have = g.pick(g.pick(seen, 2, [0] * h), 3, [0] * w)
          background = new.zip(old).map do |v, b|
            g.where("Greater", g.pick(g.pick(have, 2, 0...v.h), 3, 0...v.w), 0, b, v)
          end
          difference = nil
          new.zip(background).each_with_index do |(v, b), p|
            d = g.sub(v, b)
            d = g.max(d, g.mul(d, -1))
            d = g.pick(g.pick(d, 2, (0...h).map { |r| r >> sh }), 3, (0...w).map { |c| c >> sw }) if p > 0
            difference = difference.nil? ? d : g.add(difference, d)
          end
          difference = g.clamp(difference, 0, 3 * 255)
          least = a["least"]
          blend = Vision.f32(a["blend"])
          alpha = if blend > 0
                    part = (g.real(g.add(g.mul(difference, -1), least)) / blend).max(0.0).min(255.0)
                    (part * -1.0 + 255.0).int
                  else
                    g.where("Greater", difference, least, 255, 0)
                  end
          total = g.pick(g.pick(g.cumsum(g.cumsum(difference, 3), 2), 2, [h - 1]), 3, [w - 1])
          changed = g.above(g.real(total), Vision.f32(a["limit"]), g.flat(1, 1, 1), g.flat(1, 1, 0))
          kept = new.zip(background).map do |v, b|
            g.where("Greater", g.pick(g.pick(changed, 2, [0] * v.h), 3, [0] * v.w), 0, v, b)
          end
          [g.clamp(alpha), *kept, g.flat(1, 1, 1)]
        end
      end

      { "dotcrawl" => %w[spatial temporal], "rainbows" => %w[temporal least],
        "fieldmatch" => %w[field other y0 y1 planes shifts width], "photosensitivity" => %w[frames threshold skip bypass],
        "signalstats" => %w[check shift colour], "remap" => %w[fill], "backgroundkey" => %w[shift least blend limit] }.each do |name, attrs|
        Nodes.written(name, attrs) { |g, planes, a| Content.public_send(name, g, planes, a) }
      end
    end
  end
end
