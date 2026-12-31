# frozen_string_literal: true
# scripts/vision_filters_key.py but the alpha and key operators of keys.rb, in Ruby: the scalers for pictures of few colours, the
# rest of the colour, edge, box, whole-frame and stereo operators, and the tables over three colours. The same nodes in the same
# order.
require_relative "keys"
require_relative "near"
require_relative "measure" # Ops.distance

module UopGen
  module Vision
    module Ops
      module Keyed
        module_function

        def f32(x) = Vision.f32(x)

        # 1 where a > b or a = b, else 0.
        def bit(g, op, a, b) = g.where(op, a, b, 1, 0)

        def every(g, *bits) = bits.drop(1).reduce(bits[0]) { |x, y| g.min(x, y) }

        def some(g, *bits) = bits.drop(1).reduce(bits[0]) { |x, y| g.max(x, y) }

        def inv(g, b) = g.add(g.mul(b, -1), 1)

        # 1 where a < b, a number.
        def bit_less(g, a, b) = bit(g, "Greater", g.mul(a, -1), -b)

        # The four bytes of a pixel as one number, to compare pixels.
        def whole_pixel(g, comps)
          s = g.sum(comps[0, 3].each_with_index.map { |c, i| [c, 256**i] })
          g.add(s, g.mul(g.add(comps[3], -128), 256**3))
        end

        # An image of blocks of pixels, one block for each pixel.
        def blocks(g, rows_of)
          n = rows_of.size
          h = rows_of[0][0].h
          w = rows_of[0][0].w
          turns = ->(size) { (0...(n * size)).map { |i| i / n + i % n * size } }
          rows = rows_of.map { |row| g.pick(g.beside(*row), 3, turns.(w)) }
          g.pick(rows.drop(1).reduce(rows[0]) { |x, y| g.stack(x, y) }, 2, turns.(h))
        end

        # An image times a number for each row and one for each column.
        def by(g, v, rows = nil, cols = nil)
          [[rows, 2], [cols, 3]].each do |values, axis|
            next if values.nil?

            values = values.map { |x| x == true ? 1 : x == false ? 0 : x }
            next if values.all?(1)

            ends = [values.min, values.max].flat_map { |a| [v.lo, v.hi].map { |b| a * b } }
            dims = axis == 2 ? [1, 1, values.size, 1] : [1, 1, 1, values.size]
            v = g.make(v, ends.min, ends.max, "Mul", g.int(v), g.const(values, dims: dims))
          end
          v
        end

        # The luma of the pixel from which each pixel of the chroma is made. floor: only of the whole ones.
        def luma(g, planes, hsub, vsub)
          y, u = planes
          h, w = u.size
          g.pick(g.pick(y, 2, 0.step((h << vsub) - 1, 1 << vsub).to_a), 3, 0.step((w << hsub) - 1, 1 << hsub).to_a)
        end

        def square(g, x) = g.make(x, 0, [x.lo**2, x.hi**2].max, "Mul", g.int(x), g.int(x))

        def abs(g, v)
          v = g.max(v, g.mul(v, -1))
          v.lo = [v.lo, 0].max
          v
        end

        def far(g, a, b) = abs(g, g.sub(a, b))

        # What xbr and hqx compare colours by.
        def yuv(g, r, green, b)
          x = g.sub(r, green)
          z = g.sub(b, green)
          thousandth = ->(v) { g.div(g.add(v, g.mul(bit(g, "Greater", g.mul(v, -1), 0), 999)), 1000) }
          y = g.div(g.sum([[r, 299], [green, 587], [b, 114]]), 1000)
          u, v = [[-169, 500], [500, -81]].map { |p, q| thousandth.(g.sum([[x, p], [z, q]])) }
          [y, u, v]
        end

        # --- scalers for pictures of few colours

        def epx(g, planes, a)
          n = a["n"]
          near = planes.map { |v| Ops.around(g, v, "clamp") }
          wh = (0...9).map { |i| whole_pixel(g, near.map { |v| v[i] }) }
          memo = {}
          eq = lambda do |x, y|
            i, k = [x, y].minmax
            memo[[i, k]] ||= bit(g, "Equal", wh[i], wh[k])
          end
          a0, b, c, d, e, f, k, h, i = (0...9).to_a
          on = every(g, inv(g, eq.(b, h)), inv(g, eq.(d, f)))
          corner = {}
          [[d, b], [b, f], [d, h], [h, f]].each { |p| corner[p] = every(g, on, eq.(*p)) }
          side = lambda do |p, x, q, y|
            some(g, every(g, corner[p], inv(g, eq.(e, x))), every(g, corner[q], inv(g, eq.(e, y))))
          end
          made = if n == 2
                   [[[corner[[d, b]], d], [corner[[b, f]], f]], [[corner[[d, h]], d], [corner[[h, f]], f]]]
                 else
                   [[[corner[[d, b]], d], [side.([d, b], c, [b, f], a0), b], [corner[[b, f]], f]],
                    [[side.([d, b], k, [d, h], a0), d], nil, [side.([b, f], i, [h, f], c), f]],
                    [[corner[[d, h]], d], [side.([d, h], i, [h, f], k), h], [corner[[h, f]], f]]]
                 end
          near.map do |v|
            blocks(g, made.map { |row| row.map { |m| m.nil? ? v[e] : g.where("Equal", m[0], 1, v[m[1]], v[e]) } })
          end
        end

        def groups(text) = text.split.map { |w| w.split("=").map { |x| x.to_i(16) } }

        # The patterns of vf_hqx.c, by what they lead to
        LEFT = groups("bf=37 db=13")
        UP = groups("db=49 ef=6d")
        ALONE = groups("0b=0b fe=4a fe=1a")
        CORNER = groups("6f=2a 5b=0a bf=3a df=5a 9f=8a cf=8a ef=4e 3f=0e fb=5a bb=8a 7f=5a af=8a eb=8a")
        LEFT2 = groups("1b=03 4f=43 8b=83 6b=43")
        UP2 = groups("4b=09 8b=89 1f=19 3b=19")
        SIDES = groups("7e=2a ef=ab")
        SIDES2 = groups("bf=8f 7e=0e")
        FAR_UP = groups("f3=62 67=66 37=36 f3=f2 d7=d6 d7=16 0b=02")
        FAR_LEFT = groups("0b=08 f9=68 6d=6c 3d=3c f9=f8 dd=dc dd=1c")
        ROUND = groups("4f=4b 9f=1b 2f=0b be=0a ee=0a 7e=0a eb=4b 3b=1b")

        # For a pixel of the block: [patterns, the pair that has to differ too, the sixteenths of the pixel and the neighbours 0, 1 and 3]
        RULES = {
          2 => { [0, 0] => [
            [LEFT, "15", [12, 0, 0, 4]], [UP, "73", [12, 0, 4, 0]], [ALONE, "31", [16, 0, 0, 0]], [CORNER, "31", [12, 4, 0, 0]],
            [groups("0b=08"), "", [8, 4, 4, 0]], [groups("0b=02"), "", [8, 4, 0, 4]], [groups("2f=2f"), "", [14, 0, 1, 1]],
            [LEFT, "", [10, 0, 4, 2]], [UP, "", [10, 0, 2, 4]], [LEFT2, "", [12, 0, 0, 4]], [UP2, "", [12, 0, 4, 0]],
            [SIDES + SIDES2, "", [4, 0, 6, 6]], [groups("fb=6a 6f=6e 3f=3e fb=fa df=de df=1e"), "", [12, 4, 0, 0]],
            [groups("0a=00") + ROUND, "", [8, 0, 4, 4]], [[], "", [12, 0, 2, 2]]
          ] },
          3 => { [0, 0] => [
            [UP, "73", [12, 0, 4, 0]], [LEFT, "15", [12, 0, 0, 4]], [ALONE, "31", [16, 0, 0, 0]], [CORNER, "31", [12, 4, 0, 0]],
            [UP2, "", [12, 0, 4, 0]], [LEFT2, "", [12, 0, 0, 4]], [SIDES + SIDES2, "", [0, 0, 8, 8]], [ROUND, "", [2, 0, 7, 7]],
            [FAR_UP + FAR_LEFT, "", [12, 4, 0, 0]], [[], "", [8, 0, 4, 4]]
          ], [0, 1] => [
            [groups("fe=de 9e=16 da=12 17=16 5b=12 bb=12"), "15", [16, 0, 0, 0]],
            [groups("0f=0b 5e=0a fb=7b 3b=0b be=0a 7a=0a"), "31", [16, 0, 0, 0]], [SIDES2 + LEFT, "", [4, 0, 12, 0]],
            [groups("02=00 7c=28 ed=a9 f5=b4 d9=90"), "", [12, 0, 4, 0]],
            [groups("4f=4b fb=7b fe=7e 9f=1b 2f=0b be=0a 7e=0a fb=4b fb=db fe=de fe=56 57=56 97=16 3f=1e db=12 bb=12"), "", [14, 0, 2, 0]],
            [[], "", [16, 0, 0, 0]]
          ] },
          4 => { [0, 0] => [
            [LEFT, "15", [10, 0, 0, 6]], [UP, "73", [10, 0, 6, 0]], [ALONE, "31", [16, 0, 0, 0]], [CORNER, "31", [10, 6, 0, 0]],
            [UP, "", [12, 0, 0, 4]], [LEFT, "", [12, 0, 4, 0]], [LEFT2, "", [10, 0, 0, 6]], [UP2, "", [10, 0, 6, 0]],
            [groups("0f=0b 5e=0a 2b=0b be=0a 7a=0a ee=0a"), "", [0, 0, 8, 8]], [FAR_UP + FAR_LEFT, "", [10, 6, 0, 0]],
            [[], "", [8, 0, 4, 4]]
          ], [0, 1] => [
            [LEFT, "15", [14, 0, 0, 2]], [groups("0f=0b 2b=0b fe=4a fe=1a"), "31", [16, 0, 0, 0]], [CORNER, "31", [12, 4, 0, 0]],
            [groups("2f=2f"), "", [16, 0, 0, 0]], [groups("0a=00"), "", [10, 0, 4, 2]], [groups("0b=08"), "", [10, 2, 4, 0]],
            [groups("0b=09"), "", [10, 0, 6, 0]], [LEFT, "", [4, 0, 12, 0]], [SIDES, "", [4, 0, 8, 4]], [SIDES2, "", [0, 0, 10, 6]],
            [LEFT2, "", [14, 0, 0, 2]], [FAR_UP, "", [12, 4, 0, 0]], [ROUND, "", [8, 0, 8, 0]], [[], "", [12, 0, 4, 0]]
          ], [1, 0] => [
            [UP, "73", [14, 0, 2, 0]], [groups("0f=0b 2b=0b fe=4a fe=1a"), "31", [16, 0, 0, 0]], [CORNER, "31", [12, 4, 0, 0]],
            [groups("2f=2f"), "", [16, 0, 0, 0]], [groups("0a=00"), "", [10, 0, 2, 4]], [groups("0b=02"), "", [10, 2, 0, 4]],
            [groups("0b=03"), "", [10, 0, 0, 6]], [UP, "", [4, 0, 0, 12]], [SIDES2, "", [4, 0, 4, 8]], [SIDES, "", [0, 0, 6, 10]],
            [UP2, "", [14, 0, 2, 0]], [FAR_LEFT, "", [12, 4, 0, 0]], [ROUND, "", [8, 0, 0, 8]], [[], "", [12, 0, 0, 4]]
          ], [1, 1] => [
            [groups("7f=2b ef=ab bf=8f 7f=0f"), "31", [16, 0, 0, 0]], [CORNER, "31", [14, 2, 0, 0]], [groups("0b=03"), "", [14, 0, 0, 2]],
            [groups("0b=09"), "", [14, 0, 2, 0]], [groups("0a=00") + SIDES + SIDES2, "", [12, 0, 2, 2]],
            [FAR_UP + FAR_LEFT, "", [14, 2, 0, 0]], [[], "", [16, 0, 0, 0]]
          ] }
        }.freeze
        PAIRS = ((0...9).reject { |i| i == 4 }.map { |i| [4, i] } + [[1, 5], [3, 7], [1, 3], [5, 7]]).freeze

        # {[row, column] of the block: [[neighbour, a table of its sixteenths over which of PAIRS differ], ...]}
        def hqx_tables(n)
          (@hqx_tables ||= {})[n] ||= begin
            size = 1 << PAIRS.size
            index_of = PAIRS.each_with_index.to_h { |p, i| [p.sort, i] }
            differ = ->(a, b) { index_of.fetch([a, b].sort) }
            square = [[0, 1, 2], [3, 4, 5], [6, 7, 8]]
            rot = ->(m) { m.transpose.reverse }
            turns = if n != 3
                      [->(m) { m }, ->(m) { m.map(&:reverse) }, ->(m) { m.reverse }, ->(m) { m.reverse.map(&:reverse) }]
                    else
                      [rot, ->(m) { m }, ->(m) { rot.(rot.(rot.(m))) }, ->(m) { rot.(rot.(m)) }]
                    end
            out = {}
            turns.each do |turn|
              near = turn.(square).flatten
              places = turn.((0...n).map { |r| (0...n).map { |c| r * n + c } })
              bits = (0...9).reject { |q| q == 4 }.map { |q| [differ.(4, near[q]), q - (q > 4 ? 1 : 0)] }
              pattern = Array.new(size) { |x| bits.reduce(0) { |s, (i, at)| s | ((x >> i) & 1) << at } }
              RULES[n].each do |(r, c), rules|
                which = rules.map { |_, pair, _| pair.empty? ? nil : differ.(*pair.chars.map { |q| near[q.to_i] }) }
                chosen = Array.new(size) do |x|
                  k = rules.each_with_index.find do |(gr, _, _), j|
                    (gr.empty? || gr.any? { |mask, want| pattern[x] & mask == want }) && (which[j].nil? || (x >> which[j]) & 1 == 1)
                  end
                  k ? k[0][2] : [0, 0, 0, 0]
                end
                w = [4, 0, 1, 3].each_with_index.map { |q, j| [near[q], chosen.map { |v| v[j] }] }
                out[places[r][c].divmod(n)] = w.reject { |_, k| k.all?(0) }
              end
            end
            out
          end
        end

        def hqx(g, planes, a)
          near = planes.map { |v| Ops.around(g, v, "clamp") }
          parts = yuv(g, *planes[0, 3]).map { |v| Ops.around(g, v, "clamp") }
          cols = parts[0].zip(*parts[1..])
          differ = lambda do |i, k|
            d = cols[i].zip(cols[k], [48, 7, 6]).map { |p, q, t| g.add(far(g, p, q), -t) }
            bit(g, "Greater", some(g, *d), 0)
          end
          at = g.sum(PAIRS.each_with_index.map { |p, i| [differ.(*p), 1 << i] })
          n = a["n"]
          tables = hqx_tables(n)
          made = {}
          tables.each do |place, weights|
            w = weights.map { |i, k| [i, g.table(k, at)] }
            made[place] = near.map do |v|
              terms = w.map { |i, k| g.mul(v[i], k) }
              g.clamp(g.shr(terms.drop(1).reduce(terms[0]) { |x, y| g.add(x, y) }, 4))
            end
          end
          made[[1, 1]] = near.map { |v| v[4] } if n == 3
          (0...planes.size).map { |k| blocks(g, (0...n).map { |r| (0...n).map { |c| made[[r, c]][k] } }) }
        end

        # The neighbours that each of the four turns of xbr looks at, and the pixels of the block it changes
        XBR = ["PE PI PH PF PG PC PD PB PA G5 C4 G0 D0 C1 B1 F4 I4 H5 I5 A0 A1", "PE PC PF PB PI PA PH PD PG I4 A1 I5 H5 A0 D0 B1 C1 F4 C4 G5 G0",
               "PE PA PB PD PC PG PF PH PI C1 G0 C4 F4 G5 H5 D0 A0 B1 A1 I4 I5", "PE PG PD PH PA PI PB PF PC A0 I5 A1 B1 I4 F4 H5 G5 D0 G0 C1 C4"]
              .map(&:split).freeze
        XBR_AT = { 2 => [[0, 1, 2, 3], [2, 0, 3, 1], [3, 2, 1, 0], [1, 3, 0, 2]],
                   3 => [[0, 1, 2, 3, 4, 5, 6, 7, 8], [6, 3, 0, 7, 4, 1, 8, 5, 2], [8, 7, 6, 5, 4, 3, 2, 1, 0], [2, 5, 8, 1, 4, 7, 0, 3, 6]],
                   4 => [[15, 14, 11, 3, 7, 10, 13, 12], [3, 7, 2, 0, 1, 6, 11, 15], [0, 1, 4, 12, 8, 5, 2, 3], [12, 8, 13, 15, 14, 9, 4, 0]] }.freeze
        XBR_MIX = { 2 => [{ 3 => [0, 4, 4, 6, 6, 7], 2 => [0, 0, 0, 2, 0, 2], 1 => [0, 0, 0, 0, 2, 2] }, { 1 => 2 }],
                    3 => [{ 8 => [0, 4, 7, 8, 8, 8], 7 => [0, 0, 1, 6, 2, 6], 6 => [0, 0, 0, 2, 0, 2], 5 => [0, 0, 1, 2, 6, 6],
                            2 => [0, 0, 0, 0, 2, 2] }, { 5 => 7, 2 => 6 }],
                    4 => [{ 0 => [0, 4, 8, 8, 8, 8], 1 => [0, 0, 4, 8, 6, 8], 2 => [0, 0, 4, 6, 8, 8], 6 => [0, 0, 0, 6, 0, 6],
                            7 => [0, 0, 0, 2, 0, 2], 5 => [0, 0, 0, 2, 2, 2], 3 => [0, 0, 0, 0, 2, 2], 4 => [0, 0, 0, 0, 6, 6] },
                          { 5 => 7, 3 => 7, 4 => 6 }] }.freeze
        XBR_PLACES = { "B1" => [-2, 0], "PB" => [-1, 0], "PE" => [0, 0], "PH" => [1, 0], "H5" => [2, 0], "A1" => [-2, -1], "PA" => [-1, -1],
                       "PD" => [0, -1], "PG" => [1, -1], "G5" => [2, -1], "A0" => [-1, -2], "D0" => [0, -2], "G0" => [1, -2], "C1" => [-2, 1],
                       "PC" => [-1, 1], "PF" => [0, 1], "PI" => [1, 1], "I5" => [2, 1], "C4" => [-1, 2], "F4" => [0, 2], "I4" => [1, 2] }.freeze

        def xbr(g, planes, a)
          n = a["n"]
          rows, cols = planes[0].size.map { |size| (-2..2).to_h { |d| [d, (0...size).map { |i| (i + d).clamp(0, size - 1) }] } }
          shifted = ->(vs, name) { vs.map { |v| g.pick(g.pick(v, 2, rows[XBR_PLACES[name][0]]), 3, cols[XBR_PLACES[name][1]]) } }
          got = {}
          get = ->(name) { got[name] ||= shifted.(planes, name) }
          wholes = {}
          whole = ->(name) { wholes[name] ||= whole_pixel(g, get.(name)) }
          colours = yuv(g, planes[2], planes[1], planes[0])
          moves = {}
          moved = ->(name) { moves[name] ||= shifted.(colours, name) }
          aparts = {}
          df = lambda do |x, y|
            x, y = [x, y].sort
            aparts[[x, y]] ||= g.sum(moved.(x).zip(moved.(y)).map { |p, q| [far(g, p, q), 1] })
          end
          nears = {}
          eq = lambda do |x, y|
            x, y = [x, y].sort
            nears[[x, y]] ||= bit_less(g, df.(x, y), 155)
          end
          ne = ->(x, y) { inv(g, eq.(x, y)) }
          others = {}
          other = ->(x, y) { others[[x, y]] ||= inv(g, bit(g, "Equal", whole.(x), whole.(y))) }
          now = [get.("PE")] * (n * n)
          XBR.zip(XBR_AT[n]).each do |names, at|
            pe, pi, ph, pf, pg, pc, pd, pb, _, _, _, _, _, _, _, f4, i4, h5, i5, = names
            e = g.sum([[df.(pe, pc), 1], [df.(pe, pg), 1], [df.(pi, h5), 1], [df.(pi, f4), 1], [df.(ph, pf), 4]])
            i = g.sum([[df.(ph, pd), 1], [df.(ph, i5), 1], [df.(pf, i4), 1], [df.(pf, pb), 1], [df.(pe, pi), 4]])
            on = every(g, other.(pe, ph), other.(pe, pf), inv(g, bit(g, "Greater", e, i)))
            if n == 3
              away = some(g, every(g, ne.(pf, pb), ne.(pf, pc)), every(g, ne.(ph, pd), ne.(ph, pg)))
              behind = some(g, every(g, ne.(pf, f4), ne.(pf, i4)), every(g, ne.(ph, h5), ne.(ph, i5)))
            else
              away = every(g, ne.(pf, pb), ne.(ph, pd))
              behind = every(g, ne.(pf, i4), ne.(ph, i5))
            end
            strong = every(g, on, bit(g, "Greater", i, e), some(g, away, every(g, eq.(pe, pi), behind), eq.(pe, pg), eq.(pe, pc)))
            ke = df.(pf, pg)
            ki = df.(ph, pc)
            left = every(g, inv(g, bit(g, "Greater", g.mul(ke, 2), ki)), other.(pe, pg), other.(pd, pg))
            up = every(g, inv(g, bit(g, "Greater", g.mul(ki, 2), ke)), other.(pe, pc), other.(pb, pc))
            kind = g.add(on, g.mul(strong, g.sum([[left, 1], [up, 2]], 1)))
            to_f = bit(g, "Greater", df.(pe, pf), df.(pe, ph))
            px = get.(pf).zip(get.(ph)).map { |x, y| g.where("Equal", to_f, 1, y, x) }
            mix, source = XBR_MIX[n]
            new = now.dup
            mix.each do |k, eighths|
              w, rest = [eighths, eighths.map { |v| 8 - v }].map { |t| g.table(t, kind) }
              old = now[at[k]]
              old = old.zip(now[at[source[k]]]).map { |x, y| g.where("Equal", kind, 5, y, x) } if source.key?(k)
              each = old[0, 3].zip(px).map do |x, y|
                v = g.clamp(g.shr(g.add(g.mul(x, rest), g.mul(y, w)), 3))
                eighths.include?(4) ? g.where("Equal", w, 4, g.add(g.shr(x, 1), g.shr(y, 1)), v) : v
              end
              inner = eighths.include?(8) ? g.where("Equal", w, 8, px[3], 0) : 0
              each << g.where("Equal", w, 0, old[3], inner)
              new[at[k]] = each
            end
            now = new
          end
          (0...4).map { |k| blocks(g, (0...n).map { |r| (0...n).map { |c| now[r * n + c][k] } }) }
        end

        # --- colours

        def monochrome(g, planes, a)
          y, u, v = planes
          s = a["shrink"]
          near = g.real_table(a["near"], g.sum([[Ops.wide(g, u, y, *s), 256], [Ops.wide(g, v, y, *s), 1]]))
          level, mix, rest = %w[level mix rest].map { |k| g.real_table(a[k], y) }
          [((rest + mix * near * level) * 255.0).nearest, g.flat(u.h, u.w, 128), g.flat(v.h, v.w, 128)]
        end

        def chromanr(g, planes, a)
          hsub, vsub = a["shrink"]
          sx, sy = a["size"]
          stepx, stepy = a["step"]
          y = luma(g, planes, hsub, vsub)
          u, v = planes[1..]
          places = lambda do |n, size, step|
            at = if step == 1
                   (-size..size).map { |d| (0...n).map { |i| i + d } }
                 else
                   (0..(2 * size / step)).map { |k| (0...n).map { |i| [i - size, 0].max + k * step } }
                 end
            at.map do |i|
              [i.map { |j| j.clamp(0, n - 1) }, i.each_with_index.map { |j, q| j >= 0 && j < n && j <= q + size ? 1 : 0 }]
            end.select { |_, there| there.any?(1) }
          end
          su = [u]
          sv = [v]
          count = []
          places.(u.h, sy, stepy).each do |r, there|
            rows = [y, u, v].map { |p| g.pick(p, 2, r) }
            places.(u.w, sx, stepx).each do |c, here|
              near = rows.map { |p| g.pick(p, 3, c) }
              d = [y, u, v].zip(near).map { |p, q| Ops.distance(g, p, q) }
              d = d.map { |x| square(g, x) } if a["euclidean"] != 0
              hit = by(g, bit_less(g, g.sum(d.map { |x| [x, 1] }), a["threshold"]), there, here)
              count << hit
              su << g.mul(near[1], hit)
              sv << g.mul(near[2], hit)
            end
          end
          add = ->(all) { all.drop(1).reduce(all[0]) { |x, z| g.add(x, z) } }
          n = g.add(add.(count), 1)
          [planes[0], *[su, sv].map { |s| g.over(g.add(add.(s), g.shr(n, 1)), n, 255) }]
        end

        def yaepblur(g, planes, a)
          v = planes[0]
          r = a["radius"]
          sigma = a["sigma"]
          wide = Ops.pad(g, v, r, r, v.w + 2 * r, v.h + 2 * r, 0)
          n = 2 * r + 1
          count = v.size.map { |k| (0...k).map { |i| [i + r + 1, k].min - [i - r, 0].max } }
          total = lambda do |p|
            [[2, v.h], [3, v.w]].each do |axis, k|
              p = g.fir(p, axis, (0...k).map { |i| (0...n).map { |j| i + j } }, Array.new(k) { [1] * n })
            end
            p.hi = count[0].max * count[1].max * wide.hi**(p.hi > 255 * n * n ? 2 : 1)
            p
          end
          s = total.(wide)
          squares = total.(g.make(wide, 0, wide.hi**2, "Mul", g.int(wide), g.int(wide)))
          one = g.flat(v.h, v.w, 1)
          c = by(g, one, count[0], count[1])
          mean = g.over(s, c, 255)
          rest = g.clamp(g.sub(s, g.mul(mean, c)), 0, c.hi - 1)
          sq = g.add(g.mul(mean, s), g.over(g.mul(rest, s), c, 255 * c.hi)) # s * s / c
          var = g.clamp(g.sub(squares, sq), 0, 65_025 * c.hi / 4 + c.hi)
          var = g.over(var, c, 65_025 / 4 + 1)
          [g.over(g.add(g.mul(mean, sigma), g.mul(var, v)), g.add(var, sigma), 255)]
        end

        # --- edges

        BLUR = [[2, 4, 5, 4, 2], [4, 9, 12, 9, 4], [5, 12, 15, 12, 5]].freeze

        def edgedetect(g, planes, a)
          v = planes[0]
          low = a["low"]
          high = a["high"]
          raise Error, "edgedetect: a plane of #{v.w}x#{v.h}" if v.size.min < 5

          at = lambda do |p, y, x, m|
            g.pick(g.pick(p, 2, (m + y)...(p.h - m + y)), 3, (m + x)...(p.w - m + x))
          end
          lines = (-2..2).map { |d| g.pick(v, 2, (2 + d)...(v.h - 2 + d)) }
          pairs = [g.add(lines[0], lines[4]), g.add(lines[1], lines[3]), lines[2]]
          wide = (0...(v.w - 4)).map { |i| (0...5).map { |j| i + j } }
          s = pairs.zip(BLUR).map { |p, w| g.fir(p, 3, wide, [w] * (v.w - 4)) }
          inner = g.div(s.drop(1).reduce(s[0]) { |x, y| g.add(x, y) }, 159)
          v = Ops.overlay(g, [v, inner], 2, 2)
          near = {}
          [-1, 0, 1].each { |y| [-1, 0, 1].each { |x| near[[y, x]] = at.(v, y, x, 1) } }
          gx = g.sum([-1, 0, 1].flat_map { |y| [-1, 1].map { |x| [near[[y, x]], x * (2 - y.abs)] } })
          gy = g.sum([-1, 1].flat_map { |y| [-1, 0, 1].map { |x| [near[[y, x]], y * (2 - x.abs)] } })
          ax, ay = [gx, gy].map { |p| abs(g, p) }
          size = g.add(ax, ay)

          # directions: with gx made positive, |gy| against two angles
          flat = g.sub(g.mul(ax, 27_146), g.mul(ay, 65_536))
          steep = g.sub(g.mul(ax, 158_218), g.mul(ay, 65_536))
          horizontal = bit(g, "Greater", flat, 0)
          slanted = every(g, bit(g, "Greater", g.mul(flat, -1), 0), bit(g, "Greater", steep, 0))
          down = bit(g, "Greater", g.mul(gx, gy), 0)

          # With 0 around it, for the neighbours; p may be more than a byte.
          bordered = lambda do |p, m = 1|
            rows, cols = p.size.map { |k| (-m...(k + m)).to_a }
            out = g.pick(g.pick(p, 2, rows.map { |i| i.clamp(0, p.h - 1) }), 3, cols.map { |i| i.clamp(0, p.w - 1) })
            by(g, out, rows.map { |i| i >= 0 && i < p.h }, cols.map { |i| i >= 0 && i < p.w })
          end
          around = bordered.(size)
          most = [[1, -1], [1, 1], [0, 1], [1, 0]].map do |y, x|
            every(g, *[1, -1].map { |d| bit(g, "Greater", size, at.(around, y * d, x * d, 1)) })
          end
          keep = g.where("Equal", horizontal, 1, most[2],
                         g.where("Equal", slanted, 1, g.where("Equal", down, 1, most[1], most[0]), most[3]))
          kept = g.where("Equal", keep, 1, g.clamp(size), 0)
          # the pixels at the edge are 0, and so not above `high`
          strong = bordered.(bit(g, "Greater", kept, high))
          around8 = [-1, 0, 1].flat_map { |y| [-1, 0, 1].map { |x| [y, x] } } - [[0, 0]]
          beside = some(g, *around8.map { |y, x| at.(strong, y, x, 1) })
          found = some(g, at.(strong, 0, 0, 1), every(g, beside, bit(g, "Greater", kept, low)))
          out = bordered.(g.where("Equal", found, 1, kept, 0))
          [a["mix"] != 0 ? g.shr(g.add(out, planes[0]), 1) : out]
        end

        # --- parts of the frame

        # The inside of a box, made of the pixels of its edges.
        def delogo(g, planes, a)
          v = planes[0]
          x1, y1, x2, y2 = a["box"]
          n = (1...(x2 - x1)).to_a
          m = (1...(y2 - y1)).to_a
          return [v] if n.empty? || m.empty?

          w = x2 - x1
          h = y2 - y1
          # Three pixels of a row or a column of the box, for each place in it.
          line = lambda do |axis, where, along|
            p = g.pick(v, axis, [where])
            three = [-1, 0, 1].map { |d| g.pick(p, 5 - axis, along.map { |i| i + d }) }
            three.drop(1).reduce(three[0]) { |s, t| g.add(s, t) }
          end
          left, right = [x1, x2].map { |x| g.pick(line.(3, x, m.map { |i| y1 + i }), 3, [0] * n.size) }
          top, bottom = [y1, y2].map { |y| g.pick(line.(2, y, n.map { |i| x1 + i }), 2, [0] * m.size) }
          c = m.map { |i| i * (h - i) }
          r = n.map { |i| i * (w - i) }
          terms = [[left, c, n.map { |i| w - i }], [right, c, n], [top, m.map { |i| h - i }, r], [bottom, m, r]]
                  .map { |p, i, k| by(g, p, i, k) }
          s = terms.drop(1).reduce(terms[0]) { |x, y| g.add(x, y) }
          one = g.flat(m.size, n.size, 1)
          weight = g.mul(g.add(g.mul(by(g, one, c, nil), w), g.mul(by(g, one, nil, r), h)), 3)
          raise Error, "delogo: a box of #{w}x#{h} makes numbers above 32 bits" if 256 * weight.hi >= 2**31

          s.hi = 255 * weight.hi
          inside = g.over(g.add(s, g.shr(weight, 1)), weight, 255)
          inside = by(g, inside, m.map { |i| i > 1 && i < h - 1 }, n.map { |i| i > 1 && i < w - 1 }) if a["show"] != 0
          [Ops.overlay(g, [v, inside], x1 + 1, y1 + 1)]
        end

        # The sum, the least or the largest of all of an image, as an image of one pixel: its halves are joined until one is left.
        def whole_plane(g, v, how)
          [3, 2].each do |axis|
            while (n = v.size[axis - 2]) > 1
              half = (n + 1) / 2
              a = g.pick(v, axis, 0...half)
              b = g.pick(v, axis, (half...n).to_a + [n - 1] * (n % 2))
              if how == "sum"
                if n.odd? # the one without a partner was taken twice
                  keep = [1] * (half - 1) + [0]
                  b = axis == 2 ? by(g, b, keep, nil) : by(g, b, nil, keep)
                end
                v = g.add(a, b)
              else
                v = how == "min" ? g.min(a, b) : g.max(a, b)
              end
            end
          end
          v
        end

        # An image of one pixel, at every place of an image like `like`.
        def spread(g, v, like) = g.pick(g.pick(v, 2, [0] * like.h), 3, [0] * like.w)

        def maskfun(g, planes, a)
          out = planes.zip(a["chosen"]).map do |v, on|
            on != 0 ? g.where("Greater", v, a["low"], g.where("Greater", v, a["high"], 255, v), 0) : v
          end
          return out if a["limit"] < 0 # no sum of pixels reaches it

          total = nil
          planes.zip(a["chosen"]).each do |v, on|
            next if on == 0

            s = whole_plane(g, v, "sum")
            s.hi = [s.hi, 255 * v.h * v.w].min
            total = total.nil? ? s : g.add(total, g.pick(s, 2, [0]))
          end
          planes.zip(out).map { |v, o| g.where("Greater", spread(g, total, v), a["limit"] - 1, a["fill"], o) }
        end

        # R, G, B stretched from the frame's own least and largest of them to those asked for, in float32.
        def normalize(g, planes, a)
          low = planes.map { |v| whole_plane(g, v, "min") }
          high = planes.map { |v| whole_plane(g, v, "max") }
          independence, strength = a["mix"].map { |x| f32(x) }
          linked = f32(1.0 - independence)
          kept = f32(1.0 - strength)
          planes.each_with_index.map do |v, c|
            lo, hi = [low, high].map { |e| g.real(spread(g, e[c], v)) }
            of_all = [[low, :min], [high, :max]].map do |e, how|
              g.real(spread(g, e.drop(1).reduce(e[0]) { |x, y| g.public_send(how, x, y) }, v))
            end
            near, fa = [lo, hi].zip(of_all).map { |x, y| x * independence + y * linked }
            black, white = %w[black white].map { |k| f32(f32(a[k][c]) * strength) }
            start = lo * kept + black
            fin = hi * kept + white
            width = fa - near
            scale = (fin - start) / width.max(f32(1e-20))
            stretched = ((g.real(v) - near) * scale + start + 0.5).byte
            flat = start.int
            flat = g.clamp(g.where("Greater", flat, 255, 0, flat)) # the table's 16 bits are cut to 8
            g.above(width, 0.0, stretched, flat)
          end
        end

        # Pixels of two images by turns, from left to right and from row to row.
        def checkerboard(g, planes)
          v, q = planes
          both = g.beside(v, q)
          n = (0...(2 * v.w)).to_a
          first, second = [0, 1].map { |k| g.pick(both, 3, n.map { |i| i / 2 + (i + k) % 2 * v.w }) }
          [g.pick(g.stack(first, second), 2, (0...v.h).map { |i| i + i % 2 * v.h })]
        end

        # --- tables over three colours

        # R, G, B. at, part, step: for each value of each colour the number of the point before it, how far behind that it is, and
        # what the next point's number is more; points: R, G and B of them. point: in place of these, a function of a number.
        def lut3d(g, planes, a, point = nil)
          at, part, step = %w[at part step].map { |k| a[k].each_slice(256).to_a }
          here = at.zip(planes).map { |t, v| g.table(t, v) }
          first = here.drop(1).reduce(here[0]) { |x, y| g.add(x, y) }
          if point.nil?
            tables = a["points"].each_slice(a["points"].size / 3).to_a
            most = first.hi + step.sum(&:max) + 1
            tables = tables.map { |t| t + [0.0] * [most - t.size, 0].max } # as far as the sums may seem to go
            point = lambda do |i|
              i = g.clamp(i, 0, tables[0].size - 1)
              tables.map { |t| g.real_table(t, i) }
            end
          end
          how = a["interp"]
          return point.(first).map { |c| (c * 255.0).byte } if how == "nearest"

          d = part.zip(planes).map { |t, v| g.real_table(t, v) }
          s = step.zip(planes).map { |t, v| g.table(t, v) }
          points = {}
          corner = lambda do |name|
            points[name] ||= begin
              terms = [first] + s.zip(name.chars).select { |_, b| b == "1" }.map(&:first)
              point.(terms.drop(1).reduce(terms[0]) { |x, y| g.add(x, y) })
            end
          end
          r, green, b = d
          c0 = corner.("000")
          c1 = corner.("111")
          greater = ->(x, y, yes, no) { yes.zip(no).map { |p, q| g.real_where("Greater", x, y, p, q) } }

          # the order of the parts is that of the bytes, unless two values of a colour have the same part: so the parts themselves
          rank = part.flatten.uniq.sort.each_with_index.to_h
          key = part.map { |t| t.map { |x| rank.fetch(x) } }.zip(planes).map { |t, v| g.table(t, v) }
          out = case how
                when "tetrahedral"
                  most = g.max(g.max(key[0], key[1]), key[2])
                  least = g.min(g.min(key[0], key[1]), key[2])
                  chosen = ->(fin, of) { g.where("Equal", key[0], fin, of[0], g.where("Equal", key[1], fin, of[1], of[2])) }
                  big = g.add(first, chosen.(most, s))
                  all = [first, *s]
                  small = g.sub(all.drop(1).reduce(all[0]) { |x, y| g.add(x, y) }, chosen.(least, s))
                  x = r.max(green).max(b)
                  z = r.min(green).min(b)
                  y = r.max(green).min(r.min(green).max(b))
                  cb = point.(big)
                  cs = point.(small)
                  (0...3).map { |n| c0[n] * x.rsub(1) + cb[n] * (x - y) + cs[n] * (y - z) + c1[n] * z }
                when "trilinear"
                  lerp = ->(p, q, f) { p.zip(q).map { |m, k| m + (k - m) * f } }
                  c = %w[00 10 01 11].to_h { |i| [i, lerp.(corner.("0#{i}"), corner.("1#{i}"), r)] }
                  lerp.(lerp.(c["00"], c["10"], green), lerp.(c["01"], c["11"], green), b)
                when "pyramid"
                  value = { "r" => r, "g" => green, "b" => b }
                  others = { "r" => "gb", "g" => "rb", "b" => "rg" }
                  sum_of = lambda do |x, i, y, k, z, j, order|
                    pi = corner.(i)
                    pk = corner.(k)
                    both = corner.(j)
                    t = {}
                    t[z] = c1.zip(both).map { |p, q| p - q }
                    t[x] = pi.zip(c0).map { |p, q| p - q }
                    t[y] = pk.zip(c0).map { |p, q| p - q }
                    one, two = order.map { |name| corner.(name) }
                    (0...3).map do |n|
                      sum = c0[n] + t["r"][n] * r + t["g"][n] * green + t["b"][n] * b
                      sum + (corner.(j)[n] - one[n] - two[n] + c0[n]) * value[others[z][0]] * value[others[z][1]]
                    end
                  end
                  first_ = sum_of.("g", "010", "b", "001", "r", "011", %w[001 010])
                  second = sum_of.("r", "100", "b", "001", "g", "101", %w[001 100])
                  third = sum_of.("r", "100", "g", "010", "b", "110", %w[100 010])
                  kr, kg, kb = key
                  in_first = every(g, bit(g, "Greater", kg, kr), bit(g, "Greater", kb, kr))
                  in_second = every(g, bit(g, "Greater", kr, kg), bit(g, "Greater", kb, kg))
                  greater.(in_first, 0, first_, greater.(in_second, 0, second, third))
                else # prism
                  c = %w[001 010 011 100 101 110].to_h { |n| [n, corner.(n)] }
                  one = []
                  two = []
                  (0...3).each do |n|
                    q = c.transform_values { |v| v[n] }
                    o = c0[n]
                    e = c1[n]
                    one << (o + (q["001"] - o) * b + (q["101"] - q["001"]) * r + (q["010"] - o) * green +
                            (o - q["010"] - q["001"] + q["011"]) * b * green + (q["001"] - q["011"] - q["101"] + e) * r * green)
                    two << (o + (q["101"] - q["100"]) * b + (q["100"] - o) * r + (q["010"] - o) * green +
                            (q["100"] - q["110"] - q["101"] + e) * b * green + (o - q["010"] - q["100"] + q["110"]) * r * green)
                  end
                  greater.(key[2], key[0], one, two)
                end
          out.map { |v| (v * 255.0).byte }
        end

        # --- morphology

        def morpho(g, planes, a)
          v, element = planes
          cx = (element.w - 1) / 2
          cy = (element.h - 1) / 2
          ats = (0...element.h).flat_map { |j| (0...element.w).map { |i| [j, i] } }
          ons = ats.map { |j, i| spread(g, g.pick(g.pick(element, 2, [j]), 3, [i]), v) }
          run = lambda do |x, least|
            none = least ? 255 : 0
            out = nil
            ats.zip(ons).each do |(j, i), on|
              moved = x
              [[2, j - cy], [3, i - cx]].each do |axis, d|
                n = moved.size[axis - 2]
                next if d == 0

                if d.abs >= n
                  moved = g.flat(moved.h, moved.w, none)
                  break
                end
                kept = g.pick(moved, axis, [d, 0].max...(n + [d, 0].min))
                beyond = axis == 2 ? g.flat(d.abs, moved.w, none) : g.flat(moved.h, d.abs, none)
                moved = Ops.join(g, axis, d > 0 ? [kept, beyond] : [beyond, kept])
              end
              moved = g.where("Greater", on, 127, moved, none)
              out = out.nil? ? moved : (least ? g.min(out, moved) : g.max(out, moved))
            end
            out
          end
          mode = a["mode"]
          out = case mode
                when "erode", "dilate" then run.(v, mode == "erode")
                when "open", "tophat" then run.(run.(v, true), false)
                when "close", "blackhat" then run.(run.(v, false), true)
                else # gradient
                  g.clamp(g.sub(run.(v, false), run.(v, true)))
                end
          if mode == "tophat"
            out = g.clamp(g.sub(v, out))
          elsif mode == "blackhat"
            out = g.clamp(g.sub(out, v))
          end
          largest = spread(g, whole_plane(g, element, "max"), v)
          [g.where("Greater", largest, 127, out, v)]
        end
      end

      { "epx" => %w[n], "xbr" => %w[n], "hqx" => %w[n],
        "monochrome" => %w[near level mix rest shrink], "chromanr" => %w[threshold euclidean size step shrink],
        "yaepblur" => %w[radius sigma], "edgedetect" => %w[low high mix], "delogo" => %w[box show],
        "maskfun" => %w[low high fill limit chosen], "normalize" => %w[black white mix], "lut3d" => %w[interp at part step points],
        "morpho" => %w[mode] }.each do |name, attrs|
        Nodes.written(name, attrs) { |g, planes, a| Keyed.public_send(name, g, planes, a) }
      end
      Nodes.written("checkerboard") { |g, planes, _a| Keyed.checkerboard(g, planes) }
      Nodes.written("anaglyph", %w[matrix]) do |g, planes, a|
        a["matrix"].each_slice(6).map { |k| g.clamp(g.shr(g.sum(planes.zip(k)), 16)) }
      end
    end
  end
end
