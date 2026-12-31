# frozen_string_literal: true
# ffmpeg's deblock, bilateral and dblur: the operators of scripts/vision_filters_spatial.py and their options from
# scripts/vision_ffmpeg_spatial.py. Arithmetic on numpy.float32 is Vision.f32 of each step.
require "fiddle"
require_relative "options"

module UopGen
  module Vision
    module SpatialOps
      module_function

      F = Vision.method(:f32)

      # libm's float function of one float, as the C code calls it.
      def libm(name, x)
        @libm ||= {}
        f = @libm[name] ||= Fiddle::Function.new(Fiddle.dlopen("libm.so.6")[name], [Fiddle::TYPE_FLOAT], Fiddle::TYPE_FLOAT)
        f.call(x)
      end

      def reach_of(weak) = weak ? [-2, -1, 0, 1] : [-3, -2, -1, 0, 1, 2]

      # Of each pixel of an edge: 1 where a step beside the edge is not small.
      def bad(g, at, a)
        ath, bth, gth, dth = a["thresholds"]
        weak = a["weak"] != 0
        tests = [[g.sub(at[0], at[-1]), ath]]
        tests << [g.sub(at[-1], at[-2]), bth]
        if weak
          tests << [g.sub(at[0], at[1]), gth]
        else
          tests << [g.sub(at[1], at[2]), gth]
          tests << [g.sub(at[0], at[1]), dth]
        end
        worst = nil
        tests.each do |d, t| # |d| >= t
          over = g.where("Greater", g.max(d, g.mul(d, -1)), t - 1, 1, 0)
          worst = worst ? g.max(worst, over) : over
        end
        worst
      end

      # What each pixel of an edge gets of the step across it, in eighths.
      def steps_of(weak) = weak ? [1, 4, -4, -1] : [1, 2, 4, -4, -2, -1]

      # delta times `eighths` / 8, divided towards 0 as C does.
      def part(g, delta, eighths)
        signed = g.mul(delta, eighths)
        size = g.shr(g.max(signed, g.mul(signed, -1)), 3)
        g.where("Greater", signed, 0, size, g.mul(size, -1))
      end

      # The pixels at each offset about the edges between columns, from left to right.
      def columns(g, v, edges, a)
        reach_of(a["weak"] != 0).to_h { |off| [off, g.pick(v, 3, edges.map { |e| (e + off).clamp(0, v.w - 1) })] }
      end

      # v with its columns about the edges from `made`. No two edges reach the same pixel.
      def scatter(g, v, made, edges)
        index = (0...v.w).to_a
        made.keys.each_with_index do |off, i|
          edges.each_with_index do |e, k|
            index[e + off] = v.w + i * edges.size + k if e + off >= 0 && e + off < v.w
          end
        end
        g.pick(g.beside(v, *made.values), 3, index)
      end

      # An edge's pixels: what each becomes where the steps beside the edge are all small, and where they are not (1).
      def filtered(g, at, a)
        delta = g.sub(at[0], at[-1])
        made = steps_of(a["weak"] != 0).zip(at.to_a).to_h do |eighths, (off, v)|
          [off, g.clamp(g.add(v, part(g, delta, eighths)))]
        end
        [made, bad(g, at, a)]
      end

      # Edges between rows, one in each row of the images `at` the offsets about them: what the pixels at each offset become.
      def row_edges(g, at, a)
        made, worst = filtered(g, at, a)
        at.to_h { |off, v| [off, g.where("Greater", worst, 0, v, made[off])] }
      end

      # The C code looks at the first row that fails again and again: of each block of rows, those above it are filtered.
      def passing(g, at, made, worst, a)
        block = a["block"]
        starts = (0...worst.h).map { |y| y - y % block }
        total = g.cumsum(worst, 2)
        failed = g.sub(total, g.pick(g.cumsum(worst, 2, before: true), 2, starts))
        at.to_h { |off, v| [off, g.where("Greater", failed, 0, v, made[off])] }
      end

      def stacked(g, images) = images.drop(1).reduce(images[0]) { |top, image| g.stack(top, image) }

      # vf_deblock.c goes through blocks of `block` pixels. The function from how many rows above a row edge were changed to
      # the number below is made of every row of blocks at once, and composed in pairs, pairs of pairs and so on.
      def deblock(g, planes, a)
        v = planes[0]
        block = a["block"]
        weak = a["weak"] != 0
        across = (block...v.w).step(block).to_a
        down = (block...v.h - block).step(block).to_a
        offs = reach_of(weak)
        reach = weak ? 2 : 3
        count = down.size
        if across.empty?
          return [v] if down.empty?

          made = row_edges(g, offs.to_h { |off| [off, g.pick(v, 2, down.map { |e| e + off })] }, a)
          index = (0...v.h).to_a
          offs.each_with_index do |off, i|
            down.each_with_index { |e, k| index[e + off] = v.h + i * count + k }
          end
          return [g.pick(stacked(g, [v, *offs.map { |off| made[off] }]), 2, index)]
        end
        at = columns(g, v, across, a)
        filtered_columns, worst = filtered(g, at, a)
        return [scatter(g, v, passing(g, at, filtered_columns, worst, a), across)] if down.empty?

        rows = offs.to_h { |off| [off, g.pick(v, 2, down.map { |e| e + off })] }
        above = (0...reach).map do |r| # the rows above the edges as they are if every row of their block passes
          lines = down.map { |e| e - reach + r }
          here = at.to_h { |off, x| [off, g.pick(x, 2, lines)] }
          made = filtered_columns.to_h do |off, x|
            [off, g.where("Greater", g.pick(worst, 2, lines), 0, here[off], g.pick(x, 2, lines))]
          end
          scatter(g, g.pick(v, 2, lines), made, across)
        end

        # the row edges, where of the rows above each `changed` were filtered: an image of one row for each edge, or a number
        given = lambda do |changed|
          near = rows.dup
          above.each_with_index do |up, r|
            off = r - reach
            near[off] = if changed.is_a?(Integer)
                          changed > r ? up : rows[off]
                        else
                          g.where("Greater", changed, r, up, rows[off])
                        end
          end
          row_edges(g, near, a)
        end

        # of the rows just above each edge, how many the block they are in passes if its own row edge's rows all pass
        total = g.cumsum(worst, 2)
        head = g.pick(total, 2, [0, *down[0...-1]].map { |p| p + reach - 1 })
        tail = nil
        reach.times do |r|
          passed = g.where("Greater", g.sub(g.pick(total, 2, down.map { |e| e - reach + r }), head), 0, 0, 1)
          tail = tail ? g.add(tail, passed) : passed
        end
        first = g.pick(worst, 2, [0])
        (1...reach).each { |r| first = g.max(first, g.pick(worst, 2, [r])) }
        after = (0..reach).map do |changed|
          lower = given.(changed)
          failed = bad(g, columns(g, stacked(g, (0...reach).map { |r| lower[r] }), across, a), a)
          most = g.pick(failed, 2, (0...count).to_a)
          (1...reach).each { |r| most = g.max(most, g.pick(failed, 2, (r * count...(r + 1) * count).to_a)) }
          most = count > 1 ? g.stack(first, g.pick(most, 2, (0...count - 1).to_a)) : first
          g.where("Greater", most, 0, 0, tail)
        end
        step = 1
        while step < count # the function of a row of blocks, then of 2, 4, ...; the first one's is a constant
          inner = after.map { |f| g.pick(f, 2, (0...count).map { |k| [k - step, 0].max }) }
          after = inner.map do |i|
            out = after[reach]
            (reach - 1).downto(0) { |t| out = g.where("Equal", i, t, after[t], out) }
            out
          end
          step *= 2
        end
        edge = (0...v.w).map { |x| ((x + reach) / block - 1).clamp(0, across.size - 1) } # the edge a column may be at
        made = given.(g.pick(after[0], 3, edge))
        lower = stacked(g, (0...reach).map { |r| made[r] })
        lower_at = columns(g, lower, across, a)
        lower_filtered, lower_worst = filtered(g, lower_at, a)
        index = (0...v.h).to_a
        last = (0...v.h).to_a
        reach.times do |r|
          down.each_with_index do |e, k|
            index[e + r] = v.h + r * count + k
            last[e - reach + r] = v.h + r * count + k
          end
        end
        merged = ->(top, below) { g.pick(g.stack(top, below), 2, index) }
        at = at.to_h { |off, x| [off, merged.(x, lower_at[off])] }
        filtered_columns = filtered_columns.to_h { |off, x| [off, merged.(x, lower_filtered[off])] }
        source = merged.(v, lower)
        kept = passing(g, at, filtered_columns, merged.(worst, lower_worst), a)
        whole = scatter(g, source, kept, across)
        [g.pick(stacked(g, [whole, *(0...reach).map { |r| made[r - reach] }]), 2, last)]
      end

      # vf_bilateral.c: a recursive filter along the rows, forwards and backwards, then down and up the columns, of the pixels
      # and of their weights.
      def bilateral(g, planes, a)
        v = planes[0]
        sigma_s = F.(a["sigmaS"])
        sigma_r = F.(a["sigmaR"])
        inv_range = F.(1.0 / F.(sigma_r * 255.0))
        alpha = libm("expf", F.(-libm("sqrtf", 2.0) / sigma_s))
        keep = F.(1.0 - alpha)
        table = (0...256).map { |i| F.(alpha * libm("expf", F.(-i.to_f * inv_range))) } + [0.0] # [256]: no place before
        col = g.cols((0...v.w).to_a, v.h)
        row = g.rows((0...v.h).to_a, v.w)

        # for each pixel, the weight of the one before it (step -1) or behind it (1) along `at`, 0 where there is none
        along = lambda do |at, place, size, step|
          other = g.pick(v, at, (0...size).map { |i| (i + step).clamp(0, size - 1) })
          d = g.sub(v, other)
          edge = step < 0 ? 0 : size - 1
          near = g.clamp(g.max(d, g.mul(d, -1)), 0, 255)
          g.real_table(table, g.where("Equal", place, edge, 256, near))
        end
        ends = ->(place, edge, first, other) { g.real_where("Equal", place, edge, first, other) }

        x = g.real(v)
        one = x * 0.0 + 1.0
        rest = one * keep
        before = along.(3, col, v.w, -1)
        behind = along.(3, col, v.w, 1)
        forth = g.lrec(ends.(col, 0, x, x * keep), before, 3)
        temp = forth + g.lrec(ends.(col, v.w - 1, x, x * keep), behind, 3, back: true)
        # the last pixel's weight gets the 1 that the way back starts with
        forth = g.lrec(ends.(col, 0, one, rest), before, 3)
        factor = forth + g.lrec(ends.(col, v.w - 1, one, rest), behind, 3, back: true)
        above = along.(2, row, v.h, -1)
        below = along.(2, row, v.h, 1)
        low = v.h - 1
        got = g.lrec(ends.(row, 0, temp, temp * keep), above, 2)
        weights = g.lrec(ends.(row, 0, factor, factor * keep), above, 2)
        got += g.lrec(ends.(row, low, temp, temp * keep), below, 2, back: true)
        weights += g.lrec(ends.(row, low, factor, factor * keep), below, 2, back: true)
        [(got / weights).nearest]
      end

      # set_params of vf_dblur.c.
      def dblur_numbers(angle, radius)
        angle = F.(F.(angle) * Math::PI / F.(180.0))
        radius = F.(radius)
        mu = libm("cosf", angle)
        nu = libm("sinf", angle)
        r1 = F.(F.(mu * radius) * F.(mu * radius))
        r2 = F.(F.(nu * radius) * F.(nu * radius))
        r3 = F.(F.(F.(mu * nu) * radius) * radius)
        w1 = libm("sqrtf", F.(F.(0.25) + r1))
        w2 = libm("sqrtf", F.(F.(0.25) + r2))
        a0 = F.(F.(F.(w1 + 0.5) * F.(w2 + 0.5)) - r3.abs)
        a1 = F.(F.(0.5 + w2) - a0)
        a2 = F.(F.(0.5 + w1) - a0)
        a3 = F.(F.(a0 - w1) - w2)
        [F.(1.0 / a0), F.(-a2 / a0), F.(-a1 / a0), F.(-a3 / a0), r3 > 0]
      end

      # vf_dblur.c: the rows from the second one down, each along x from the row above it, then those but the last up.
      def dblur(g, planes, a)
        v = planes[0]
        b0, b1, q, c, forward = dblur_numbers(a["angle"], a["radius"])
        x = g.real(v)
        if v.h > 1
          first = g.pick(x, 2, [0])
          down = g.dblur_rows(g.pick(x, 2, (1...v.h).to_a), first, b0, b1, q, c, !forward, false)
          x = Real.new(g, v.h, down.w, g.op("Concat", first.name, down.name, axis: 2), -1e30, 1e30)
          last = g.pick(x, 2, [v.h - 1])
          up = g.dblur_rows(g.pick(x, 2, (0...v.h - 1).to_a), last, b0, b1, q, c, forward, true)
          x = Real.new(g, v.h, up.w, g.op("Concat", up.name, last.name, axis: 2), -1e30, 1e30)
        end
        [x.nearest]
      end
    end

    { "bilateral" => %w[sigmaS sigmaR], "dblur" => %w[angle radius], "deblock" => %w[block weak thresholds] }.each do |name, attrs|
      Nodes.written(name, attrs) { |g, planes, a| SpatialOps.public_send(name, g, planes, a) }
    end

    module FFmpeg
      module SpatialOptions
        module_function

        def deblock(f, o)
          weak = FFmpeg.choice(o, "filter", "strong", { "weak" => true, "strong" => false, "0" => true, "1" => false })
          block = FFmpeg.int_option(o, "block", 8, 4, 512)
          # floats of the options times the largest pixel, cut to an int
          thresholds = [["alpha", 0.098], ["beta", 0.05], ["gamma", 0.05], ["delta", 0.05]].map do |k, d|
            Vision.f32(Vision.f32(FFmpeg.float_option(o, k, d, 0, 1)) * 255.0).to_i
          end
          if block < (weak ? 4 : 6)
            raise Error, "deblock: with block=#{block} an edge's pixels are those of the next one too"
          end

          FFmpeg.planes(o, f).each do |p|
            _, w = f.size(p)
            over = w % block
            if w > block && over != 0 && over < (weak ? 2 : 3)
              raise Error, "deblock: a plane #{w} wide, whose last edge takes pixels from beyond the frame"
            end

            f.on([p], "deblock", block: block, weak: weak ? 1 : 0, thresholds: thresholds)
          end
          nil
        end

        def bilateral(f, o)
          sigma_s = FFmpeg.float_option(o, "sigmaS", 0.1, 0, 512)
          sigma_r = FFmpeg.float_option(o, "sigmaR", 0.1, 0, 1)
          raise Error, "bilateral: with sigmaR=0 the C code's table begins with a NaN" if Vision.f32(sigma_r) == 0

          bits = FFmpeg.int_option(o, "planes", 1, 0, 15)
          f.sub.size.times do |p|
            f.on([p], "bilateral", sigmaS: Vision.f32(sigma_s), sigmaR: Vision.f32(sigma_r)) if (bits >> p) & 1 == 1
          end
          nil
        end

        def dblur(f, o)
          angle = FFmpeg.float_option(o, "angle", 45, 0, 360)
          radius = FFmpeg.float_option(o, "radius", 5, 0, 8192)
          FFmpeg.planes(o, f).each { |p| f.on([p], "dblur", angle: Vision.f32(angle), radius: Vision.f32(radius)) }
          nil
        end
      end

      every = [*PLANAR, *YUVA, "gbrap"]
      filter("bilateral", every, %w[sigmaS sigmaR planes], &one { |f, o| SpatialOptions.bilateral(f, o) })
      filter("dblur", every, %w[angle radius planes], &one { |f, o| SpatialOptions.dblur(f, o) })
      filter("deblock", every, %w[filter block alpha beta gamma delta planes], &one { |f, o| SpatialOptions.deblock(f, o) })
    end
  end
end
