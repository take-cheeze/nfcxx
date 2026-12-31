# frozen_string_literal: true
# ffmpeg's v360: scripts/vision_filters_360.py and _v360 of vision_ffmpeg_denoise.py in Ruby. Which pixels each pixel of the result is
# made of depends on the options and the sizes alone: it is worked out here, a pixel at a time, in float32 and with the C library's
# functions, and the model has a place and two fractions for each pixel.
require "fiddle"
require_relative "warp"

module UopGen
  module Vision
    module V360
      RIGHT, LEFT, UP, DOWN, FRONT, BACK = 0, 1, 2, 3, 4, 5
      PI = Math::PI
      NAMES = { "e" => "e", "equirect" => "e", "c3x2" => "c3x2", "c6x1" => "c6x1", "c1x6" => "c1x6", "flat" => "flat", "rectilinear" => "flat",
                "gnomonic" => "flat", "dfisheye" => "dfisheye", "sg" => "sg", "mercator" => "mercator", "ball" => "ball",
                "fisheye" => "fisheye", "cylindrical" => "cylindrical", "hequirect" => "he", "he" => "he" }.freeze
      INTERP = { "near" => "near", "nearest" => "near", "line" => "line", "linear" => "line", "lagrange9" => "lagrange9", "cube" => "cube",
                 "cubic" => "cube", "sp16" => "sp16", "spline16" => "sp16" }.freeze
      TAPS = { "near" => 1, "line" => 2, "lagrange9" => 3, "cube" => 4, "sp16" => 4 }.freeze
      FIRST = { 1 => 1, 2 => 1, 3 => 1, 4 => 0 }.freeze
      CUBES = { "c3x2" => [3, 2], "c6x1" => [6, 1], "c1x6" => [1, 6] }.freeze
      # for a place beyond the left, right, upper, lower edge of a face: the face that is there, and its u and v as multiples of (u, v)
      NEXT = [[[FRONT, 1, 0, 0, 1], [BACK, 1, 0, 0, 1], [LEFT, 0, 1, -1, 0], [LEFT, 0, -1, 1, 0], [LEFT, 1, 0, 0, 1], [RIGHT, 1, 0, 0, 1]],
              [[BACK, 1, 0, 0, 1], [FRONT, 1, 0, 0, 1], [RIGHT, 0, -1, 1, 0], [RIGHT, 0, 1, -1, 0], [RIGHT, 1, 0, 0, 1], [LEFT, 1, 0, 0, 1]],
              [[UP, 0, 1, -1, 0], [UP, 0, -1, 1, 0], [BACK, -1, 0, 0, -1], [FRONT, 1, 0, 0, 1], [UP, 1, 0, 0, 1], [UP, -1, 0, 0, -1]],
              [[DOWN, 0, -1, 1, 0], [DOWN, 0, 1, -1, 0], [FRONT, 1, 0, 0, 1], [BACK, -1, 0, 0, -1], [DOWN, 1, 0, 0, 1], [DOWN, -1, 0, 0, -1]]].freeze

      module_function

      def f32(x) = [x].pack("f").unpack1("f")

      # A function of the C library, of float32 numbers.
      def c(name, *args)
        fn = (@fns ||= {})[name] ||= begin
          @libm ||= Fiddle.dlopen("libm.so.6")
          Fiddle::Function.new(@libm[name], [Fiddle::TYPE_FLOAT] * args.size, Fiddle::TYPE_FLOAT)
        end
        fn.call(*args.map { |a| f32(a) })
      end

      def add(a, b) = f32(a + b)
      def sub(a, b) = f32(a - b)
      def mul(a, b) = f32(a * b)
      def div(a, b) = f32(a.to_f / b)
      def root(x) = x < 0 ? Float::NAN : f32(Math.sqrt(x))

      # (int) as x86 does it: the least number for what is too large and for a NaN.
      def int(x) = x.abs < 2.0**31 ? x.to_i : -(2**31)

      def lrint(x) = x.abs < 2.0**31 ? x.round(half: :even) : 0

      def floor(x) = x.finite? ? x.floor.to_f : x

      def wrap32(x) = ((x + 2**31) & 0xffffffff) - 2**31

      def rescale(x, s) = sub(div(add(mul(2.0, f32(x)), 1.0), f32(s)), 1.0)

      def scale(x, s) = mul(add(mul(0.5, x), 0.5), sub(f32(s), 1.0))

      # --- from a pixel of the result to a direction

      def sphere(phi, theta)
        cos = c("cosf", theta)
        [mul(cos, c("sinf", phi)), c("sinf", theta), mul(cos, c("cosf", phi))]
      end

      def out_e(i, j, w, h, a) = sphere(mul(rescale(i, w), a["range"][0]), mul(rescale(j, h), a["range"][1]))

      def out_he(i, j, w, h, _a) = sphere(f32(rescale(i, w) * (PI / 2)), f32(rescale(j, h) * (PI / 2)))

      def out_flat(i, j, w, h, a) = [mul(a["range"][0], rescale(i, w)), mul(a["range"][1], rescale(j, h)), 1.0]

      def out_sg(i, j, w, h, a)
        x, y = mul(rescale(i, w), a["range"][0]), mul(rescale(j, h), a["range"][1])
        r = c("hypotf", x, y)
        theta = mul(c("atanf", r), 2.0)
        sin = c("sinf", theta)
        [mul(div(x, r), sin), mul(div(y, r), sin), c("cosf", theta)]
      end

      def out_fisheye(i, j, w, h, a)
        x, y = mul(a["range"][0], rescale(i, w)), mul(a["range"][1], rescale(j, h))
        phi, theta = c("atan2f", y, x), f32(PI / 2 * sub(1.0, c("hypotf", x, y)))
        cos = c("cosf", theta)
        [mul(cos, c("cosf", phi)), mul(cos, c("sinf", phi)), c("sinf", theta)]
      end

      def out_dfisheye(i, j, w, h, a)
        ew = mul(f32(w), 0.5)
        right = f32(i) >= ew
        m = right ? 1.0 : -1.0
        x = mul(a["range"][0], rescale(right ? int(sub(f32(i), ew)) : i, ew))
        y = mul(a["range"][1], rescale(j, h))
        r = c("hypotf", x, y)
        lh, theta = r > 0 ? r : 1.0, f32(m * (PI / 2) * sub(1.0, r))
        cos = c("cosf", theta)
        [div(mul(mul(cos, m), x), lh), div(mul(cos, y), lh), c("sinf", theta)]
      end

      def out_cylindrical(i, j, w, h, a) = sphere(mul(a["range"][0], rescale(i, w)), c("atanf", mul(a["range"][1], rescale(j, h))))

      def out_mercator(i, j, w, h, _a)
        phi, y = f32(rescale(i, w) * PI + PI / 2), f32(rescale(j, h) * PI)
        e2 = c("expf", mul(2.0, y))
        d = add(e2, 1.0)
        sin = div(mul(2.0, c("expf", y)), d)
        [mul(-sin, c("cosf", phi)), div(sub(e2, 1.0), d), mul(sin, c("sinf", phi))]
      end

      def out_ball(i, j, w, h, _a)
        x, y = rescale(i, w), rescale(j, h)
        r = c("hypotf", x, y)
        z, lh = mul(mul(2.0, r), root(sub(1.0, mul(r, r)))), r > 0 ? r : 1.0
        return [0.0, 1.0, 0.0] unless r <= 1

        [div(mul(z, x), lh), div(mul(z, y), lh), sub(1.0, mul(mul(2.0, r), r))]
      end

      # --- the six faces of a cube

      def pads(fixed, part, w, h, across, down)
        [[w, across], [h, down]].map { |n, k| fixed > 0 ? sub(1.0, div(f32(fixed), div(f32(n), f32(k)))) : sub(1.0, f32(part)) }
      end

      # Where the faces begin in n rows or columns.
      def starts(n, k)
        e = div(f32(n), f32(k))
        [(0..k).map { |i| mul(e, f32(i)).ceil }, e]
      end

      # By a quarter for each.
      def turn(u, v, rotation)
        case rotation % 4
        when 0 then [u, v]
        when 1 then [-v, u]
        when 2 then [-u, -v]
        else [v, -u]
        end
      end

      def out_cube(i, j, w, h, a)
        across, down = CUBES[a["to"]]
        (us, ew), (vs, eh) = starts(w, across), starts(h, down)
        pad = pads(a["fixed"][1], a["part"][1], w, h, across, down)
        col, row = int(floor(div(f32(i), ew))), int(floor(div(f32(j), eh)))
        face = col + across * row
        u, v = rescale(i - us[col], us[col + 1] - us[col]), rescale(j - vs[row], vs[row + 1] - vs[row])
        u, v = turn(div(u, pad[0]), div(v, pad[1]), -a["faces"][1]["turn"][face])
        case a["faces"][1]["order"][face]
        when RIGHT then [1.0, v, -u]
        when LEFT then [-1.0, v, u]
        when UP then [u, -1.0, v]
        when DOWN then [u, 1.0, -v]
        when FRONT then [u, v, 1.0]
        else [-u, v, -1.0]
        end
      end

      # [4 x 4 columns, 4 x 4 rows, du, dv]
      def in_cube(vec, w, h, a)
        across, down = CUBES[a["from"]]
        (us, _), (vs, _) = starts(w, across), starts(h, down)
        pad = pads(a["fixed"][0], a["part"][0], w, h, across, down)
        order, turns = a["faces"][0]["order"], a["faces"][0]["turn"]
        x, y, z = vec
        phi, theta = c("atan2f", x, z), c("asinf", y)
        p = phi
        q = PI / 4
        if p >= -q && p < q then d, p = FRONT, p
        elsif p >= -3 * q && p < -q then d, p = LEFT, p + PI / 2
        elsif p >= q && p < 3 * q then d, p = RIGHT, p - PI / 2
        else d, p = BACK, p + (p > 0 ? -PI : PI)
        end
        p = f32(p)
        limit = c("atanf", c("cosf", p))
        d = theta > limit ? DOWN : (theta < -limit ? UP : d)
        by = d <= LEFT ? x : (d <= DOWN ? y : z)
        u = div(d <= LEFT ? -z : (d == UP ? -x : x), by)
        v = div(if d == RIGHT then y elsif d == LEFT then -y elsif d <= DOWN then -z elsif d == FRONT then y else -y end, by)
        face = order[d]
        u, v = turn(u, v, turns[face])
        ew = us[face % across + 1] - us[face % across]
        eh = vs[face / across + 1] - vs[face / across]
        u = sub(mul(mul(0.5, f32(ew)), add(mul(u, pad[0]), 1.0)), 0.5)
        v = sub(mul(mul(0.5, f32(eh)), add(mul(v, pad[1]), 1.0)), 0.5)
        ui, vi = int(floor(u)), int(floor(v))
        du, dv = sub(u, f32(ui)), sub(v, f32(vi))
        ru = Array.new(4) { Array.new(4) }
        rv = Array.new(4) { Array.new(4) }
        4.times do |row|
          4.times do |col|
            nu, nv = wrap32(ui + col - 1), wrap32(vi + row - 1)
            if nu >= 0 && nu < ew && nv >= 0 && nv < eh
              ru[row][col], rv[row][col] = us[face % across] + nu, vs[face / across] + nv
            else # on another face, or in no place that there is
              ru[row][col], rv[row][col] = beyond(d, nu, nv, ew, eh, pad, us, vs, across, order, turns, face)
            end
          end
        end
        [ru, rv, du, dv]
      end

      def beyond(d, nu, nv, ew, eh, pad, us, vs, across, order, turns, face)
        u = div(sub(div(mul(2.0, f32(nu)), f32(ew)), 1.0), pad[0])
        v = div(sub(div(mul(2.0, f32(nv)), f32(eh)), 1.0), pad[1])
        u, v = turn(u, v, -turns[face])
        over = [u < -1, u >= 1, v < -1, v >= 1]
        corner = (over[0] || over[1]) && (over[2] || over[3])
        nd, x, y = d, u, v
        over.each_with_index do |there, side|
          next unless there && !corner

          m = NEXT[side][d]
          step = f32(2 - side % 2 * 4)
          pu, pv = side < 2 ? [add(u, step), v] : [u, add(v, step)]
          nd = m[0]
          x = add(mul(f32(m[1]), pu), mul(f32(m[2]), pv))
          y = add(mul(f32(m[3]), pu), mul(f32(m[4]), pv))
        end
        face = order[nd]
        x, y = turn(x, y, turns[face])
        col, row = face % across, face / across
        ew, eh = us[col + 1] - us[col], vs[row + 1] - vs[row]
        [us[col] + lrint(mul(mul(0.5, f32(ew)), add(mul(x, pad[0]), 1.0))).clamp(0, ew - 1),
         vs[row] + lrint(mul(mul(0.5, f32(eh)), add(mul(y, pad[1]), 1.0))).clamp(0, eh - 1)]
      end

      # --- from a direction to 4 x 4 pixels of the input, and how far the point is from the second one

      def near(u, v, w, h, seen = true, wide = nil)
        ui, vi = int(floor(u)), int(floor(v))
        du, dv = sub(u, f32(ui)), sub(v, f32(vi))
        cols = (-1..2).map { |k| seen ? wrap32(ui + k).clamp(0, (wide || w) - 1) : 0 }
        rows = (-1..2).map { |k| seen ? wrap32(vi + k).clamp(0, h - 1) : 0 }
        [[cols] * 4, rows.map { |r| [r] * 4 }, du, dv]
      end

      def inside(u, v, w, h)
        ui, vi = int(floor(u)), int(floor(v))
        vi >= 0 && vi < h && ui >= 0 && ui < w
      end

      def in_e(vec, w, h, a)
        u = scale(div(c("atan2f", vec[0], vec[2]), a["inner"][0]), w)
        v = scale(div(c("asinf", vec[1]), a["inner"][1]), h)
        ui, vi = int(floor(u)), int(floor(v))
        cols = (-1..2).map { |k| wrap32(ui + k) }
        rows = (-1..2).map { |k| wrap32(vi + k) }
        us = rows.map do |r|
          cols.map { |q| (r < 0 || r >= h ? wrap32(q + w / 2) : q) % w } # over a pole
        end
        vs = rows.map do |r|
          n = r < 0 ? wrap32(-r) : (r >= h ? wrap32(2 * h - 1 - r) : r)
          [n.clamp(0, h - 1)] * 4
        end
        [us, vs, sub(u, f32(ui)), sub(v, f32(vi))]
      end

      def in_he(vec, w, h, _a)
        phi = f32(c("atan2f", vec[0], vec[2]) / (PI / 2))
        theta = f32(c("asinf", vec[1]) / (PI / 2))
        near(scale(phi, w), scale(theta, h), w, h)
      end

      def in_flat(vec, w, h, a)
        r = c("tanf", c("acosf", vec[2]))
        r = c("hypotf", w, h) unless r.abs < f32(1e+6)
        far = c("hypotf", vec[0], vec[1])
        k = far <= f32(1e-6) ? 1.0 : div(r, far)
        before = vec[2] >= 0
        u, v = [[vec[0], a["inner"][0], w], [vec[1], a["inner"][1], h]].map { |p, q, n| before ? scale(div(mul(p, k), q), n) : 0.0 }
        near(u, v, w, h, inside(u, v, w, h) && before)
      end

      def in_sg(vec, w, h, a)
        r = c("tanf", mul(c("acosf", vec[2]), 0.5))
        k = div(r, c("hypotf", vec[0], vec[1]))
        x, y = div(mul(vec[0], k), a["inner"][0]), div(mul(vec[1], k), a["inner"][1])
        u, v = scale(x, w), scale(y, h)
        seen = x.finite? && y.finite? && inside(u, v, w, h)
        us, vs, du, dv = near(u, v, w, h, seen)
        [us, vs, seen ? du : 0.0, seen ? dv : 0.0]
      end

      def in_fisheye(vec, w, h, a)
        r = c("hypotf", vec[0], vec[1])
        lh, phi = r > 0 ? r : 1.0, f32(c("atan2f", r, vec[2]) / PI)
        u, v = [0, 1].map { |i| div(mul(div(vec[i], lh), phi), a["inner"][i]) }
        seen = u.abs < 0.5 && v.abs < 0.5
        us, vs, du, dv = near(scale(mul(u, 2.0), w), scale(mul(v, 2.0), h), w, h, seen)
        [us, vs, seen ? du : 0.0, seen ? dv : 0.0]
      end

      def in_dfisheye(vec, w, h, a)
        ew, r = mul(f32(w), 0.5), c("hypotf", vec[0], vec[1])
        lh, theta = r > 0 ? r : 1.0, f32(c("acosf", vec[2].abs) / PI)
        u, v = [[vec[0], a["inner"][0], ew], [vec[1], a["inner"][1], h]].map { |p, k, n| scale(div(mul(theta, div(p, lh)), k), n) }
        before = vec[2] >= 0
        us, vs, du, dv = near(before ? u : sub(sub(ew, u), 1.0), v, w, h, true, sub(ew, 1.0).to_i + 1)
        shift = before ? ew.ceil : 0
        [us.map { |row| row.map { |n| n + shift } }, vs, du, dv]
      end

      def in_cylindrical(vec, w, h, a)
        theta = c("asinf", vec[1])
        u = scale(div(c("atan2f", vec[0], vec[2]), a["inner"][0]), w)
        v = scale(div(c("tanf", theta), a["inner"][1]), h)
        most = PI * f32(Float(a["high"])) / 180
        near(u, v, w, h, inside(u, v, w, h) && theta.abs <= most)
      end

      def in_mercator(vec, w, h, _a)
        theta = f32(c("logf", div(add(1.0, vec[1]), sub(1.0, vec[1]))) / (2 * PI))
        theta = theta.clamp(-1.0, 1.0) unless theta.nan?
        near(scale(f32(c("atan2f", vec[0], vec[2]) / PI), w), scale(theta, h), w, h)
      end

      def in_ball(vec, w, h, _a)
        r, l = f32(root(sub(1.0, vec[2])) / Math.sqrt(2)), c("hypotf", vec[0], vec[1])
        d = l > 0 ? l : 1.0
        near(scale(div(mul(r, vec[0]), d), w), scale(div(mul(r, vec[1]), d), h), w, h)
      end

      # Of quaternions.
      def times(a, b)
        term = lambda do |first, rest|
          rest.reduce(mul(a[first[0]], b[first[1]])) { |s, (i, j, sign)| sign > 0 ? add(s, mul(a[i], b[j])) : sub(s, mul(a[i], b[j])) }
        end
        [term.([0, 0], [[1, 1, -1], [2, 2, -1], [3, 3, -1]]), term.([1, 0], [[0, 1, 1], [2, 3, 1], [3, 2, -1]]),
         term.([2, 0], [[0, 2, 1], [3, 1, 1], [1, 3, -1]]), term.([3, 0], [[0, 3, 1], [1, 2, 1], [2, 1, -1]])]
      end

      def rotation(angles, order)
        half = angles.map { |v| mul(f32(f32(v) * PI / 180), 0.5) }
        sy, sp, sr = half.map { |v| c("sinf", v) }
        cy, cp, cr = half.map { |v| c("cosf", v) }
        o = 0.0
        turns = { "y" => [cy, o, sy, o], "p" => [cp, sp, o, o], "r" => [cr, o, o, sr] }
        order.chars.reduce([1.0, o, o, o]) { |q, k| times(q, turns[k]) }
      end

      def normal(vec)
        n = root(add(add(mul(vec[0], vec[0]), mul(vec[1], vec[1])), mul(vec[2], vec[2])))
        vec.map { |p| div(p, n) }
      end

      OUT = %w[e he flat sg fisheye dfisheye cylindrical mercator ball].to_h { |n| [n, "out_#{n}"] }.merge(CUBES.keys.to_h { |n| [n, "out_cube"] }).freeze
      IN = %w[e he flat sg fisheye dfisheye cylindrical mercator ball].to_h { |n| [n, "in_#{n}"] }.merge(CUBES.keys.to_h { |n| [n, "in_cube"] }).freeze

      # For one pixel of a result w x h, from an input iw x ih: [us, vs, du, dv], 4 x 4 columns and rows, and the fractions.
      def place(i, j, w, h, iw, ih, a, q)
        vec = a["transpose"][1] != 0 ? send(OUT[a["to"]], j, i, h, w, a) : send(OUT[a["to"]], i, j, w, h, a)
        vec = normal([add(vec[0], f32(a["shift"][0])), add(vec[1], f32(a["shift"][1])), vec[2]])
        vec = normal(times(times(q, [0.0, *vec]), [q[0], -q[1], -q[2], -q[3]]).drop(1))
        vec = vec.zip(a["flip"]).map { |p, m| mul(p, m != 0 ? -1.0 : 1.0) }
        if a["transpose"][0] != 0
          vs, us, du, dv = send(IN[a["from"]], vec, ih, iw, a)
        else
          us, vs, du, dv = send(IN[a["from"]], vec, iw, ih, a)
        end
        us = us.map { |r| r.map { |n| iw - 1 - n } } if a["back"][0] != 0
        vs = vs.map { |r| r.map { |n| ih - 1 - n } } if a["back"][1] != 0
        [us, vs, du, dv]
      end

      # How much the pixels in the 2, 3 or 4 columns (or rows) count, by the fraction t: Reals.
      def kernel(interp, t)
        case interp
        when "line" then [t.rsub(1.0), t]
        when "lagrange9"
          a = (t - 1.0) * (t - 2.0) * 0.5
          b = t * -1.0 * (t - 2.0)
          [a, b, t * (t - 1.0) * 0.5]
        when "cube"
          tt = t * t
          ttt = tt * t
          x = t * -1.0 / 3.0 + tt / 2.0 - ttt / 6.0
          y = (t / 2.0).rsub(1.0) - tt + ttt / 2.0
          z = t + tt / 2.0 - ttt / 2.0
          [x, y, z, t * -1.0 / 6.0 + ttt / 6.0]
        else # sp16
          n = ->(p, q = 1) { div(f32(p), f32(q)) }
          x = ((t * div(n.(-1), n.(3)) + n.(0.8)) * t - n.(7, 15)) * t
          y = ((t - n.(9, 5)) * t - n.(0.2)) * t + 1.0
          z = (t.rsub(n.(6, 5)) * t + n.(0.8)) * t
          [x, y, z, ((t * n.(1, 3) - n.(0.2)) * t - n.(2, 15)) * t]
        end
      end

      # Each pixel's place is that of its first pixel. Where its pixels are no block of the picture, a block of them is put below it.
      def operator(g, planes, a)
        v = planes[0]
        w, h = a["size"]
        n = TAPS[a["interp"]]
        a = a.merge("range" => a["range"].map { |x| f32(Float(x)) }, "inner" => a["inner"].map { |x| f32(Float(x)) },
                    "faces" => %w[into outof].map { |k| { "order" => a[k][0, 6], "turn" => a[k][6..] } })
        q = rotation(a["angles"], a["turns"])
        first = FIRST[n]
        at = Array.new(h) { Array.new(w, 0) }
        fu = Array.new(h) { Array.new(w, 0.0) }
        fv = Array.new(h) { Array.new(w, 0.0) }
        blocks = {}
        raise Error, "v360: #{v.w} columns" if n > 1 && v.w < n

        h.times do |y|
          w.times do |x|
            us, vs, du, dv = place(x, y, w, h, v.w, v.h, a, q)
            if n == 1
              r, c_ = lrint(dv) + 1, lrint(du) + 1
              at[y][x] = vs[r][c_] * v.w + us[r][c_]
              next
            end
            us, vs = [us, vs].map { |k| k[first, n].map { |row| row[first, n] } }
            flat = us.zip(vs).flat_map { |ur, vr| ur.zip(vr).map { |p, r| r * v.w + p } }
            whole = n.times.all? { |r| n.times.all? { |k| us[r][k] == us[0][0] + k && vs[r][k] == vs[0][0] + r } }
            none = du.nan? || dv.nan? # no weight at all: ffmpeg's result is 0
            flat = [-1] * flat.size if none
            whole = false if none
            at[y][x] = flat[0]
            fu[y][x], fv[y][x] = none ? [0.0, 0.0] : [du, dv]
            at[y][x] = -1 - (blocks[flat] ||= blocks.size) unless whole
          end
        end
        unless blocks.empty?
          per = v.w / n
          below = Array.new(-(-blocks.size / per) * n) { Array.new(v.w, 0) }
          blocks.keys.each_with_index do |b, i|
            y, x = i / per * n, i % per * n
            n.times { |r| below[y + r][x, n] = b[r * n, n] }
          end
          at = at.map { |row| row.map { |p| p < 0 ? (v.h + (-1 - p) / per * n) * v.w + (-1 - p) % per * n : p } }
          extra = g.taken(v, g.plane(below.map { |row| row.map { |p| [p, 0].max } }))
          if below.any? { |row| row.any?(&:negative?) }
            empty = g.plane(below.map { |row| row.map { |p| p < 0 ? 1 : 0 } })
            extra = g.where("Equal", empty, 1, 0, extra)
          end
          v = g.stack(v, extra)
        end
        at = g.plane(at)
        return [g.taken(v, at)] if n == 1

        cols = kernel(a["interp"], g.real_plane(fu))
        rows = kernel(a["interp"], g.real_plane(fv))
        total = nil
        n.times do |y|
          n.times do |x|
            pixel = g.taken(v, g.add(at, y * v.w + x))
            t = g.mul(pixel, (cols[x] * rows[y] * 16_385.0).round)
            total = total ? g.add(total, t) : t
          end
        end
        [g.clamp(g.shr(total, 14))]
      end

      Nodes.written("v360", %w[from to interp size range inner high angles turns shift flip back transpose into outof fixed part]) do |g, planes, a|
        V360.operator(g, planes, a)
      end

      # --- the options

      T = Text
      F = FFmpeg

      # The fields of view across and down, from the one from corner to corner.
      def fov(kind, d, w, h)
        w, h, d = f32(w), f32(h), f32(d)
        case kind
        when "e" then [d, mul(d, 0.5)]
        when "sg"
          far = mul(0.5, c("hypotf", w, h))
          far = div(far, c("tanf", d * PI / 720))
          [w, h].map { |v| f32(mul(mul(2.0, c("atan2f", mul(v, 0.5), far)), 360.0) / PI) }
        when "dfisheye"
          far = c("hypotf", mul(w, 0.5), h)
          [mul(div(mul(0.5, w), far), d), mul(div(h, far), d)]
        when "fisheye"
          far = c("hypotf", w, h)
          [mul(div(w, far), d), mul(div(h, far), d)]
        else
          da = c("tanf", mul(0.5, [d, 359.0].min) * PI / 180)
          far = c("hypotf", w, h)
          [w, h].map { |v| f32(mul(c("atan2f", mul(da, v), far), 360.0) / PI) }.map { |v| v < 0 ? add(v, 360.0) : v }
        end
      end

      def views(o, prefix, kind, w, h)
        got = %w[h_fov v_fov].map { |k| f32(F.float_option(o, prefix + k, 0, 0, 360)) }
        full = { "flat" => [90, 45], "cylindrical" => [90, 45], "sg" => [180, 180], "dfisheye" => [180, 180], "fisheye" => [180, 180] }
        got = got.zip(full.fetch(kind, [360, 180])).map { |v, d| v == 0 ? f32(d) : v }
        d = F.float_option(o, "#{prefix}d_fov", 0, 0, 360)
        d > 0 ? fov(kind, d, w, h) : got
      end

      # What the prepare_ functions make of the fields of view.
      def ranges(kind, view, outer)
        h, v = view
        r = case kind
            when "e" then view.map { |x| x * PI / 360 }
            when "sg" then view.map { |x| c("tanf", [x, 359.0].min * PI / 720) }
            when "flat" then view.map { |x| c("tanf", mul(0.5, x) * PI / 180) }
            when "cylindrical" then [PI * h / 360, c("tanf", mul(0.5, v) * PI / 180)]
            when "fisheye", "dfisheye" then view.map { |x| div(x, outer || kind == "fisheye" ? 180.0 : 360.0) }
            else [1.0, 1.0]
            end
        raise Error, "v360: a field of view of #{h}x#{v}" unless r.all? { |x| x.to_f.finite? && x != 0 }

        r.map { |x| F::Warp.repr(f32(x)) }
      end

      def faces(o, side)
        order, turns = o.fetch("#{side}_forder", "rludfb"), o.fetch("#{side}_frot", "000000")
        if order[0, 6].chars.sort != "rludfb".chars.sort || turns.size < 6 || turns[0, 6].chars.any? { |ch| !"0123".include?(ch) }
          raise Error, "v360: #{side}_forder=#{order} and #{side}_frot=#{turns}"
        end
        list = order[0, 6].chars.map { |ch| "rludfb".index(ch) }
        (side == "out" ? list : (0..5).map { |i| list.index(i) }) + turns[0, 6].chars.map(&:to_i)
      end

      # The size of the result: given, or so that the pixels of a sphere stay about as large.
      def sized(o, src, dst, w, h, transposed)
        wf, hf = case src
                 when "c3x2" then [mul(div(f32(w), 3.0), 4.0), h]
                 when "c1x6" then [mul(f32(w), 4.0), div(f32(h), 3.0)]
                 when "c6x1" then [mul(div(f32(w), 3.0), 2.0), mul(f32(h), 2.0)]
                 when "fisheye" then [w * 2, h]
                 when "cylindrical" then [w, mul(f32(h), 2.0)]
                 when "he" then [mul(f32(w), 2.0), h]
                 else [w, %w[sg mercator ball].include?(src) ? div(f32(h), 2.0) : h]
                 end
        wf, hf = f32(wf), f32(hf)
        wf, hf = case dst
                 when "c3x2" then [mul(div(wf, 4.0), 3.0), hf]
                 when "c1x6" then [div(wf, 4.0), mul(hf, 3.0)]
                 when "c6x1" then [mul(div(wf, 2.0), 3.0), div(hf, 2.0)]
                 when "fisheye" then [mul(wf, 0.5), hf]
                 when "cylindrical" then [wf, mul(hf, 0.5)]
                 when "he" then [div(wf, 2.0), hf]
                 else [wf, %w[sg mercator ball].include?(dst) ? mul(hf, 2.0) : hf]
                 end
        size = [wf.round(half: :even), hf.round(half: :even)]
        own = %w[w h].map { |k| F.int_option(o, k, 0, 0, 32_767) }
        return own if own.all? { |x| x != 0 }

        if own.any? { |x| x != 0 }
          given = %w[h_fov v_fov].map { |k| F.float_option(o, k, 0, 0, 360) }
          raise Error, "v360: w or h alone" unless dst == "flat" && given.all? { |x| x != 0 } && F.float_option(o, "d_fov", 0, 0, 360) == 0

          t = given.map { |x| c("tanf", f32(x) * PI / 360) }
          return own[0] != 0 ? [own[0], mul(div(f32(own[0]), t[0]), t[1]).to_i] : [mul(div(f32(own[1]), t[1]), t[0]).to_i, own[1]]
        end
        transposed ? size.reverse : size
      end

      def filter_(f, o)
        src, dst = F.choice(o, "input", "e", NAMES), F.choice(o, "output", "c3x2", NAMES)
        stereos = { "2d" => 0, "0" => 0, "sbs" => 1, "tb" => 2, "1" => 1, "2" => 2 }
        if F.choice(o, "out_stereo", "2d", stereos) != 0
          raise Error, "v360: out_stereo, for which ffmpeg 6.1.1 writes only one of the two pictures"
        end
        raise Error, "v360: alpha_mask" if T.switch(o.fetch("alpha_mask", "0"))

        stereo = F.choice(o, "in_stereo", "2d", stereos)
        iw, ih = f.w / (stereo == 1 ? 2 : 1), f.h / (stereo == 2 ? 2 : 1)
        flags = %w[h_flip v_flip d_flip ih_flip iv_flip in_trans out_trans].to_h { |k| [k, T.switch(o.fetch(k, "0")) ? 1 : 0] }
        w, h = sized(o, src, dst, iw, ih, flags["in_trans"] != flags["out_trans"])
        raise Error, "v360: from #{iw}x#{ih} to #{w}x#{h}" if [w, h, iw, ih].min < 1 || [w, h, iw, ih].max > 32_767

        inner = views(o, "i", src, iw, ih)
        turns = o.fetch("rorder", "ypr")[0, 3]
        turns = "ypr" if turns.size < 3 || turns.chars.any? { |ch| !"ypr".include?(ch) }
        a = { from: src, to: dst, interp: F.choice(o, "interp", "line", INTERP), range: ranges(dst, views(o, "", dst, w, h), true),
              inner: ranges(src, inner, false), high: F::Warp.repr(inner[1]),
              angles: %w[yaw pitch roll].map { |k| f32(F.float_option(o, k, 0, -180, 180)) }, turns: turns,
              shift: %w[h_offset v_offset].map { |k| f32(F.float_option(o, k, 0, -1, 1)) },
              flip: %w[h_flip v_flip d_flip].map { |k| flags[k] }, back: [flags["ih_flip"], flags["iv_flip"]],
              transpose: [flags["in_trans"], flags["out_trans"]], into: faces(o, "in"), outof: faces(o, "out"),
              fixed: %w[fin_pad fout_pad].map { |k| F.int_option(o, k, 0, 0, 100) },
              part: %w[in_pad out_pad].map { |k| f32(F.float_option(o, k, 0, 0, 0.1)) } }
        f.sub.each_with_index do |(sw, sh), p|
          f.lines[p] << "crop 0 0 #{-(-ih >> sh)} #{-(-iw >> sw)}" if stereo != 0
          f.on([p], "v360", size: [-(-w >> sw), -(-h >> sh)], **a)
        end
        f.w, f.h = w, h
        nil
      end
    end

    module FFmpeg
      filter("v360", [*PLANAR, *YUVA, "gbrap"],
             %w[input output interp w h in_stereo out_stereo in_forder out_forder in_frot out_frot in_pad out_pad fin_pad fout_pad yaw pitch
                roll rorder h_fov v_fov d_fov h_flip v_flip d_flip ih_flip iv_flip in_trans out_trans ih_fov iv_fov id_fov h_offset v_offset
                alpha_mask], &one { |f, o| V360.filter_(f, o) })
    end
  end
end
