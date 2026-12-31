# frozen_string_literal: true
# The filters that measure (scripts/vision_ffmpeg_measure.py and vision_filters_measure.py): the picture goes through, and the
# model writes what it finds into states that the reports (../reports.rb) read after each frame.
require_relative "options"
require_relative "../reports"

module UopGen
  module Vision
    module Measure
      module_function

      def distance(g, a, b)
        d = g.sub(g.max(a, b), g.min(a, b))
        d.lo = [d.lo, 0].max
        d.hi = [d.hi, 255].min
        d
      end

      # An int32 image of no negative numbers -> its four bytes, beside one another (axis 3) or one below the other (2)
      def bytes(g, v, axis = 3)
        parts = Array.new(4) do
          high = g.shr(v, 8)
          part = g.clamp(g.sub(v, g.mul(high, 256)))
          v = high
          part
        end
        axis == 3 ? g.beside(*parts) : parts.drop(1).reduce(parts[0]) { |x, p| g.stack(x, p) }
      end

      def down(g, v) = g.pick(g.cumsum(v, 2), 2, [v.h - 1])
      def along(g, v) = g.pick(g.cumsum(v, 3), 3, [v.w - 1])
      def span(g, v, axis, from, to) = g.pick(v, axis, (from...to).to_a)

      def rowdiff(g, planes, a)
        x, y = planes
        if a["kind"] == "squares"
          d = g.sub(x, y)
          d = g.mul(d, d)
        else
          d = distance(g, x, y)
          d = g.where("Greater", d, 0, 0, 1) if a["kind"] == "equal"
        end
        [bytes(g, along(g, d))]
      end

      def blocks(g, planes, _a)
        x, y = planes
        across = (0...(x.w / 4)).map { |i| 4 * i }
        down_ = (0...(x.h / 4)).map { |i| 4 * i }
        cells = lambda do |v|
          [[3, across], [2, down_]].each do |axis, starts|
            total = nil
            4.times do |k|
              got = g.pick(v, axis, starts.map { |s| s + k })
              total = total ? g.add(total, got) : got
            end
            v = total
          end
          v
        end
        [x, y, g.add(g.mul(x, x), g.mul(y, y)), g.mul(x, y)].map { |v| bytes(g, cells.(v)) }
      end

      def counts(g, planes, a)
        below = a["below"] != 0 ? 1 : 0
        v = g.where("Greater", planes[0], a["level"], 1 - below, below)
        [bytes(g, along(g, v)), bytes(g, down(g, v), 2)]
      end

      def sums(g, planes, _a)
        v = planes.drop(1).reduce(planes[0]) { |x, p| g.add(x, p) }
        [bytes(g, along(g, v)), bytes(g, down(g, v), 2)]
      end

      def framesad(g, planes, _a)
        n = planes.size / 2
        planes[0, n].zip(planes[n..]).map { |x, y| bytes(g, along(g, distance(g, x, y))) } + planes[0, n]
      end

      def freeze(g, planes, a)
        n = planes.size / 2
        new = planes[0, n]
        old = planes[n, n]
        seen = planes[2 * n]
        total = nil
        new.zip(old) do |x, y|
          d = down(g, along(g, distance(g, x, y)))
          total = total ? g.add(total, d) : d
        end
        frozen = g.where("Greater", total, a["most"], 0, g.where("Greater", seen, 0, 1, 0))
        kept = new.zip(old).map do |x, y|
          by = g.pick(g.pick(frozen, 2, [0] * x.h), 3, [0] * x.w)
          g.clamp(g.where("Greater", by, 0, y, x))
        end
        [g.clamp(frozen), *kept, g.flat(1, 1, 1)]
      end

      def motion(g, planes, a)
        v, low, high = planes
        taps = a["taps"]
        blur = lambda do |u, axis, shift|
          n = u.size[axis - 2]
          total = nil
          taps.each_with_index do |weight, k|
            places = (0...n).map { |i| (i - 2 + k).abs }
            got = g.mul(g.pick(u, axis, places.map { |p| p < n ? p : 2 * n - 1 - p }), weight)
            total = total ? g.add(total, got) : got
          end
          g.shr(total, shift)
        end
        made = blur.(blur.(v, 2, 8), 3, 15)
        last = g.add(g.mul(high, 256), low)
        top = g.shr(made, 8)
        [bytes(g, along(g, distance(g, made, last))), g.clamp(g.sub(made, g.mul(top, 256))), g.clamp(top)]
      end

      def absd(g, a, b) = g.sub(g.max(a, b), g.min(a, b))

      def ints(g, vals) = g.beside(*vals.map { |v| bytes(g, v) })

      def idet(g, planes, _a)
        n = planes.size / 3
        new = planes[0, n]
        last = planes[n, n]
        before = planes[2 * n, n]
        count = planes[3 * n]
        chosen = lambda do |least, x, y|
          by = g.pick(g.pick(count, 2, [0] * y.h), 3, [0] * y.w)
          g.where("Greater", by, least, x, y)
        end
        sums_ = []
        new.zip(last, before) do |x, y, z|
          next unless x.h >= 5

          own = ->(v) { span(g, v, 2, 2, v.h - 2) }
          around = ->(v) { g.add(span(g, v, 2, 1, v.h - 3), span(g, v, 2, 3, v.h - 1)) }
          total = ->(u, v) { along(g, absd(g, u, v)) }
          prev = chosen.(1, z, y)
          start = chosen.(0, y, x)
          mine = around.(y)
          its = around.(x)
          list = []
          list << total.(mine, g.mul(own.(prev), 2))
          list << total.(mine, g.mul(own.(x), 2))
          list << total.(mine, g.mul(own.(y), 2))
          list << total.(own.(y), own.(prev))
          list << total.(its, g.mul(own.(start), 2))
          list << total.(its, g.mul(own.(x), 2))
          list << total.(own.(x), own.(start))
          sums_ << ints(g, list)
        end
        more = g.clamp(g.add(count, 1), 0, 2)
        [*sums_, *new, *last, more]
      end

      def siti(g, planes, a)
        v = planes[0]
        v = g.clamp(g.table((0...256).map { |i| 255 * (i - 16).clamp(0, 219) / 219 }, v)) if a["full"] == 0
        rows = ->(u, k) { span(g, u, 2, k, u.h - 2 + k) }
        cols = ->(u, k) { span(g, u, 3, k, u.w - 2 + k) }
        across = g.add(g.add(rows.(v, 0), rows.(v, 2)), g.mul(rows.(v, 1), 2))
        x = g.sub(cols.(across, 0), cols.(across, 2))
        down_ = g.add(g.add(cols.(v, 0), cols.(v, 2)), g.mul(cols.(v, 1), 2))
        y = g.sub(rows.(down_, 0), rows.(down_, 2))
        m = g.add(g.mul(x, x), g.mul(y, y))
        parts = Array.new(3) do
          high = g.shr(m, 8)
          part = g.clamp(g.sub(m, g.mul(high, 256)))
          m = high
          part
        end
        [v, g.beside(*parts)]
      end

      def bordered(g, v, top, bottom, left, right)
        if left > 0 || right > 0
          v = g.beside(*(left > 0 ? [g.flat(v.h, left, 0)] : []), v, *(right > 0 ? [g.flat(v.h, right, 0)] : []))
        end
        v = g.stack(g.flat(top, v.w, 0), v) if top > 0
        bottom > 0 ? g.stack(v, g.flat(bottom, v.w, 0)) : v
      end

      def blur(g, planes, a)
        src = planes[0]
        h = src.h
        w = src.w
        soft = src
        if h > 4 && w > 4
          part = ->(v, dy, dx) { span(g, span(g, v, 2, 2 + dy, h - 2 + dy), 3, 2 + dx, w - 2 + dx) }
          total = nil
          [[15, 12, 5], [12, 9, 4], [5, 4, 2]].each_with_index do |weights, dy|
            [dy, -dy].uniq.each do |sy|
              [-2, -1, 0, 1, 2].each do |dx|
                t = g.mul(part.(src, sy, dx), weights[dx.abs])
                total = total ? g.add(total, t) : t
              end
            end
          end
          inner = g.clamp(g.div(total, 159))
          middle = span(g, src, 2, 2, h - 2)
          middle = g.beside(g.pick(middle, 3, [0, 1]), inner, g.pick(middle, 3, [w - 2, w - 1]))
          soft = g.stack(g.stack(g.pick(src, 2, [0, 1]), middle), g.pick(src, 2, [h - 2, h - 1]))
        end

        rows = ->(u, k) { span(g, u, 2, k, u.h - 2 + k) }
        cols = ->(u, k) { span(g, u, 3, k, u.w - 2 + k) }
        x = g.add(g.add(rows.(soft, 0), rows.(soft, 2)), g.mul(rows.(soft, 1), 2))
        gx = g.sub(cols.(x, 2), cols.(x, 0))
        y = g.add(g.add(cols.(soft, 0), cols.(soft, 2)), g.mul(cols.(soft, 1), 2))
        gy = g.sub(rows.(y, 2), rows.(y, 0))
        ax = g.max(gx, g.mul(gx, -1))
        strength = g.add(ax, g.max(gy, g.mul(gy, -1)))
        ay = g.mul(g.where("Greater", g.mul(gx, -1), 0, g.mul(gy, -1), gy), 65_536)
        low = g.mul(ax, 27_146)
        high = g.mul(ax, 158_218)
        below = g.mul(low, -1)
        under = g.mul(high, -1)
        way = g.where("Greater", ay, low, g.where("Greater", high, ay, 1, 3),
                      g.where("Greater", low, ay,
                              g.where("Greater", ay, below, 2,
                                      g.where("Greater", ay, under, g.where("Greater", below, ay, 0, 3), 3)), 3))

        beside = lambda do |row, col|
          down_ = (0...(h - 2)).map { |i| i + row - 1 }
          across = (0...(w - 2)).map { |j| j + col - 1 }
          v = g.pick(g.pick(strength, 2, down_.map { |i| i.clamp(0, h - 3) }), 3, across.map { |j| j.clamp(0, w - 3) })
          v = g.where("Greater", g.striped(down_.map { |i| i >= 0 && i < h - 2 ? 1 : 0 }, w - 2), 0, v, 0) if row != 1
          v = g.where("Greater", g.cols(across.map { |j| j >= 0 && j < w - 2 ? 1 : 0 }, h - 2), 0, v, 0) if col != 1
          v
        end

        pairs = [[[2, 0], [0, 2]], [[0, 0], [2, 2]], [[1, 0], [1, 2]]]
        one = pairs.map { |p| beside.(*p[0]) }
        one << beside.(0, 1)
        two = pairs.map { |p| beside.(*p[1]) }
        two << beside.(2, 1)

        of = lambda do |four|
          first = g.where("Greater", way, 2, four[3], four[2])
          g.where("Greater", way, 1, first, g.where("Greater", way, 0, four[1], four[0]))
        end
        first = of.(one)
        second = g.where("Greater", strength, of.(two), g.clamp(strength), 0)
        largest = g.where("Greater", strength, first, second, 0)
        strong = g.where("Greater", largest, a["high"], 1, 0)
        padded = bordered(g, strong, 1, 1, 1, 1)
        near = nil
        [0, 1, 2].each do |dy|
          [0, 1, 2].each do |dx|
            next if dy == 1 && dx == 1

            v = span(g, span(g, padded, 2, dy, dy + h - 2), 3, dx, dx + w - 2)
            near = near ? g.max(near, v) : v
          end
        end
        edges = g.where("Greater", largest, a["high"], largest,
                        g.where("Greater", largest, a["low"], g.where("Greater", near, 0, largest, 0), 0))
        [soft, bordered(g, g.clamp(edges), 1, 1, 1, 1), bordered(g, g.clamp(way, 0, 3), 1, 1, 1, 1)]
      end

      def hand(_g, planes, _a) = planes.dup
    end

    { "hand" => [], "idet" => [], "siti" => ["full"], "blur" => %w[low high], "rowdiff" => ["kind"], "blocks" => [],
      "counts" => %w[level below], "sums" => [], "framesad" => [], "freeze" => ["most"], "motion" => ["taps"] }.each do |name, attrs|
      Nodes.written(name, attrs) { |g, planes, a| Measure.public_send(name, g, planes, a) }
    end

    module FFmpeg
      # the filters of two videos, whose states may be those of a graph of several ("more": their further planes)
      PAIRS = %w[psnr identity msad ssim corr vif more].freeze

      module Measuring
        TAPS = [0.054488685, 0.244201342, 0.402619947, 0.244201342, 0.054488685]
               .map { |v| (Vision.f32(v) * 32768).round(half: :even) }.freeze

        module_function

        # Only of frames as the video has them: what is printed counts them.
        def whole(f, name)
          raise Error, "#{name}: behind a filter over time" if f.timed || f.several || !f.view.empty? || f.window != Window.new
        end

        def time(f, name)
          raise Error, "#{name}: the times of the frames are not known" unless f.timing

          step, per = f.timing
          per = per.to_r
          { "step" => step, "tb" => [per.denominator, per.numerator] }
        end

        def measure(f, report, states, node, inputs, info, **attrs)
          at = f.states.size
          made = states.map { |size| f.state(size) }
          f.node!(node, inputs, made.map(&:last), **attrs)
          f.reports << { "kind" => report, "at" => at, "n" => made.size }.merge(info)
          made
        end

        def planes_of(f)
          if f.comps.include?("r")
            letters = "rgba".chars.select { |c| f.comps.include?(c) }
            return [letters.join.upcase, letters.map { |c| f.comps.index(c) }]
          end
          n = f.sub.size
          ["YUVA"[0, n], (0...n).to_a]
        end

        def pair(name, fs)
          a, b = fs
          whole(a, name)
          raise Error, "#{name}: of two videos of one size and format" unless [a.fmt, a.w, a.h] == [b.fmt, b.w, b.h]

          a.flush
          b.flush
          letters, order = planes_of(a)
          [a, b, { "letters" => letters, "order" => order, "planes" => (0...a.sub.size).map { |p| a.size(p) } }]
        end

        def difference(name, kind, fs)
          a, b, info = pair(name, fs)
          info["planes"].each_with_index do |(h, _w), p|
            measure(a, p == 0 ? name : "more", [[h, 4]], "rowdiff", [a.names[p], b.names[p]], p == 0 ? info : {}, kind: kind)
          end
          a
        end

        def ssim(fs)
          a, b, info = pair("ssim", fs)
          info["planes"].each_with_index do |(h, w), p|
            raise Error, "ssim: a plane of #{w}x#{h}" if h < 8 || w < 8

            measure(a, p == 0 ? "ssim" : "more", [[h / 4, 4 * (w / 4)]] * 4, "blocks", [a.names[p], b.names[p]], p == 0 ? info : {})
          end
          a
        end

        def counted(f, name, level, below, info)
          h, w = f.size(0)
          f.flush
          measure(f, name, [[h, 4], [4, w]], "counts", [f.names[0]], { "w" => w, "h" => h }.merge(info), level: level, below: below)
          nil
        end

        def blackdetect(f, o)
          whole(f, "blackdetect")
          d = FFmpeg.float_option(o, "d", 2, 0, 1e300)
          pic = FFmpeg.float_option(o, "pic_th", 0.98, 0, 1)
          pix = FFmpeg.float_option(o, "pix_th", 0.1, 0, 1)
          level = (f.full ? pix * 255 : 16 + pix * 219).to_i
          counted(f, "blackdetect", level, 1, { "d" => d, "ratio" => pic }.merge(time(f, "blackdetect")))
        end

        def bbox(f, o)
          whole(f, "bbox")
          counted(f, "bbox", FFmpeg.int_option(o, "min_val", 16, 0, 255), 0, time(f, "bbox"))
        end

        def cropdetect(f, o)
          whole(f, "cropdetect")
          raise Error, "cropdetect: mode=mvedges needs the motion vectors of the decoder" unless %w[black 0].include?(o.fetch("mode", "black"))

          limit = Vision.f32(FFmpeg.float_option(o, "limit", 24.0 / 255, 0, 65_535))
          info = { "limit" => limit, "round" => FFmpeg.int_option(o, "round", 16, 0, 2**30),
                   "skip" => FFmpeg.int_option(o, "skip", 2, 0, 2**30),
                   "reset" => FFmpeg.int_option(o, o.key?("reset") ? "reset" : "reset_count", 0, 0, 2**30),
                   "outliers" => FFmpeg.int_option(o, "max_outliers", 0, 0, 2**30), "of" => PACKED.include?(f.fmt) ? 3 : 1 }
                 .merge(time(f, "cropdetect"))
          h, w = f.size(0)
          f.flush
          measure(f, "cropdetect", [[h, 4], [4, w]], "sums", f.names[0, info["of"]], { "w" => w, "h" => h }.merge(info))
          nil
        end

        # The planes that scene_sad compares
        def every(f, name)
          whole(f, name)
          f.flush
          f.sub.each { |_, sh| raise Error, "#{name}: #{f.h} rows of #{f.fmt}" if f.h % (1 << sh) != 0 }
          (0...f.sub.size).map { |p| f.size(p) }
        end

        def scdet(f, o)
          raise Error, "scdet: sc_pass keeps the frames by what is in them" if FFmpeg::T.switch(o.fetch("sc_pass", "0"))

          threshold = FFmpeg.float_option(o, o.key?("threshold") ? "threshold" : "t", 10, 0, 100)
          sizes = every(f, "scdet")
          sizes = sizes[0, 1] unless PACKED.include?(f.fmt)
          n = sizes.size
          at = f.states.size
          rows = sizes.map { |h, _| f.state([h, 4]) }
          last = sizes.map { |size| f.state(size) }
          f.node!("framesad", [*f.names[0, n], *last.map(&:first)], [*rows, *last].map(&:last))
          f.reports << { "kind" => "scdet", "at" => at, "n" => n, "threshold" => threshold,
                         "count" => sizes.sum { |h, w| h * w } }.merge(time(f, "scdet"))
          nil
        end

        def noise(text)
          m = /\A(.*?)dB\z/m.match(text)
          v = m ? 10**(FFmpeg::T.number(m[1]) / 20) : FFmpeg::T.number(text)
          raise Error, "freezedetect: a noise of #{Kernel.format('%g', v)}" unless v >= 0 && v <= 1

          v
        end

        def freezedetect(f, o)
          noise_ = noise(o.fetch("noise", "0.001"))
          seconds = FFmpeg.float_option(o, "duration", 2, 0, 1e9)
          sizes = every(f, "freezedetect")
          count = sizes.sum { |h, w| h * w }
          raise Error, "freezedetect: #{f.w}x#{f.h}, more than 2^31 in a sum" if count * 255 >= 2**31

          most = (noise_ * count * 256).to_i
          most += 1 while (most + 1).to_f / count / 256 <= noise_
          most -= 1 while most >= 0 && most.to_f / count / 256 > noise_
          at = f.states.size
          flag = f.state([1, 1])
          kept = sizes.map { |size| f.state(size) }
          seen = f.state([1, 1])
          f.node!("freeze", [*f.names, *kept.map(&:first), seen[0]], [flag, *kept, seen].map(&:last), most: most)
          f.reports << { "kind" => "freezedetect", "at" => at, "n" => 1,
                         "duration" => (seconds * 1_000_000).round(half: :even) }.merge(time(f, "freezedetect"))
          nil
        end

        def vmafmotion(f, _o)
          whole(f, "vmafmotion")
          h, w = f.size(0)
          raise Error, "vmafmotion: #{w}x#{h}" if w < 3 || h < 3

          f.flush
          at = f.states.size
          rows = f.state([h, 4])
          low = f.state([h, w])
          high = f.state([h, w])
          f.node!("motion", [f.names[0], low[0], high[0]], [rows, low, high].map(&:last), taps: TAPS)
          f.reports << { "kind" => "vmafmotion", "at" => at, "n" => 1, "pixels" => w * h }
          nil
        end

        def hand(f, name, planes, info)
          f.flush
          sizes = planes.map { |p| f.size(p) }
          measure(f, name, sizes, "hand", planes.map { |p| f.names[p] }, { "planes" => sizes }.merge(info))
          nil
        end

        def idet(f, o)
          whole(f, "idet")
          if FFmpeg.int_option(o, "analyze_interlaced_flag", 0, 0, 2**31 - 1) != 0
            raise Error, "idet: analyze_interlaced_flag changes which frames are marked"
          end

          info = [["intl_thres", 1.04], ["prog_thres", 1.5], ["rep_thres", 3.0]]
                 .to_h { |k, d| [k, FFmpeg.float_option(o, k, d, -1, 3.4e38)] }
          FFmpeg.float_option(o, "half_life", 0, -1, 2**31 - 1)
          f.flush
          sizes = (0...f.sub.size).map { |p| f.size(p) }
          at = f.states.size
          sums = sizes.select { |h, _| h >= 5 }.map { |h, _| f.state([h - 4, 7 * 4]) }
          last = sizes.map { |size| f.state(size) }
          before = sizes.map { |size| f.state(size) }
          count = f.state([1, 1])
          f.node!("idet", [*f.names, *last.map(&:first), *before.map(&:first), count[0]], [*sums, *last, *before, count].map(&:last))
          f.reports << { "kind" => "idet", "at" => at, "n" => sums.size,
                         "heights" => sizes.filter_map { |h, _| h if h >= 5 } }.merge(info)
          f.field = "?"
          nil
        end

        def siti(f, o)
          whole(f, "siti")
          return unless FFmpeg::T.switch(o.fetch("print_summary", "0"))

          h, w = f.size(0)
          raise Error, "siti: #{w}x#{h}" if w < 3 || h < 3

          f.flush
          measure(f, "siti", [[h, w], [h - 2, 3 * (w - 2)]], "siti", [f.names[0]], { "size" => [h, w] }, full: f.full ? 1 : 0)
          nil
        end

        def blurdetect(f, o)
          whole(f, "blurdetect")
          raise Error, "blurdetect: only planes=1 (the first plane)" if FFmpeg.int_option(o, "planes", 1, 0, 15) != 1

          low, high = [["low", 15], ["high", 30]].map { |k, d| Vision.f32(FFmpeg.float_option(o, k, Vision.f32(d / 255.0), 0, 1)) }
          h, w = f.size(0)
          bw, bh = %w[block_width block_height].map { |k| FFmpeg.int_option(o, k, -1, -1, 2**31 - 1) }
          bw, bh = w, h if bw < 1 || bh < 1
          raise Error, "blurdetect: blocks of #{bw}x#{bh} in #{w}x#{h}" if w < 3 || h < 3 || bw > w || bh > h

          f.flush
          info = { "size" => [h, w], "radius" => FFmpeg.int_option(o, "radius", 50, 1, 100),
                   "pct" => FFmpeg.int_option(o, "block_pct", 80, 1, 100), "bw" => bw, "bh" => bh }
          measure(f, "blurdetect", [[h, w]] * 3, "blur", [f.names[0]], info, low: (low * 255 + 0.5).to_i, high: (high * 255 + 0.5).to_i)
          nil
        end

        def blockdetect(f, o)
          whole(f, "blockdetect")
          mask = FFmpeg.int_option(o, "planes", 1, 0, 15)
          planes = (0...f.sub.size).select { |p| (mask >> p) & 1 == 1 }
          raise Error, "blockdetect: no plane" if planes.empty?

          hand(f, "blockdetect", planes, { "least" => FFmpeg.int_option(o, "period_min", 3, 2, 32),
                                           "most" => FFmpeg.int_option(o, "period_max", 24, 2, 64), "size" => f.w * f.h })
        end

        def blackframe(f, o)
          whole(f, "blackframe")
          amount = FFmpeg.int_option(o, "amount", 98, 0, 100)
          level = FFmpeg.int_option(o, o.key?("threshold") ? "threshold" : "thresh", 32, 0, 255)
          counted(f, "blackframe", level - 1, 1, { "amount" => amount }.merge(time(f, "blackframe")))
        end

        def corr(fs)
          a, b = fs
          whole(a, "corr")
          raise Error, "corr: of two videos of one size and format" unless [a.fmt, a.w, a.h] == [b.fmt, b.w, b.h]

          a.flush
          b.flush
          letters, order = planes_of(a)
          sizes = (0...a.sub.size).map { |p| a.size(p) }
          measure(a, "corr", sizes * 2, "hand", [*a.names, *b.names], { "letters" => letters, "order" => order, "planes" => sizes })
          a
        end

        def vif(fs)
          a, b = fs
          whole(a, "vif")
          raise Error, "vif: of two videos of one size and format" unless [a.fmt, a.w, a.h] == [b.fmt, b.w, b.h]

          a.flush
          b.flush
          raise Error, "vif: of #{a.w}x#{a.h}: at least 40 each way" if a.size(0).min < 40

          measure(a, "vif", [a.size(0)] * 2, "hand", [a.names[0], b.names[0]], { "planes" => [a.size(0)] })
          a
        end
      end

      interleaved = %w[rgb24 bgr24 rgba bgra argb abgr]
      planar = ["gray", "gbrp", *P4, "gbrap", *YUVA]
      all = ["gray", "gbrp", *P4, *interleaved, *YUVA]
      yuv = ["gray", *P4, *YUVA]
      any = ["gray", "gbrp", *P4, "gbrap", *YUVA]

      filter("psnr", planar, []) { |fs, _| Measuring.difference("psnr", "squares", fs) }
      filter("identity", planar, []) { |fs, _| Measuring.difference("identity", "equal", fs) }
      filter("msad", planar, []) { |fs, _| Measuring.difference("msad", "distances", fs) }
      filter("ssim", ["gray", "gbrp", *P4, "gbrap"], []) { |fs, _| Measuring.ssim(fs) }
      filter("blackdetect", yuv, ["d/black_min_duration", "pic_th/picture_black_ratio_th", "pix_th/pixel_black_th"],
             &one { |f, o| Measuring.blackdetect(f, o) })
      filter("bbox", yuv, ["min_val"], &one { |f, o| Measuring.bbox(f, o) })
      filter("cropdetect", ["gray", *P4, "rgb24", "bgr24"], %w[limit round reset skip reset_count max_outliers mode],
             &one { |f, o| Measuring.cropdetect(f, o) })
      filter("scdet", ["gray", *P4, *interleaved], %w[threshold sc_pass t s], &one { |f, o| Measuring.scdet(f, o) })
      filter("freezedetect", all, ["noise/n", "duration/d"], &one { |f, o| Measuring.freezedetect(f, o) })
      filter("vmafmotion", yuv, [], &one { |f, o| Measuring.vmafmotion(f, o) })
      filter("corr", ["gray", *P4, *YUVA, "gbrp", "gbrap"], []) { |fs, _| Measuring.corr(fs) }
      filter("vif", ["gray", *P4], []) { |fs, _| Measuring.vif(fs) }
      filter("idet", yuv, %w[intl_thres prog_thres rep_thres half_life analyze_interlaced_flag], &one { |f, o| Measuring.idet(f, o) })
      filter("siti", %w[yuv420p yuv422p], ["print_summary"], &one { |f, o| Measuring.siti(f, o) })
      filter("blurdetect", any, %w[high low radius block_pct block_width block_height planes], &one { |f, o| Measuring.blurdetect(f, o) })
      filter("blockdetect", any, %w[period_min period_max planes], &one { |f, o| Measuring.blockdetect(f, o) })
      filter("blackframe", %w[gray yuv420p yuv422p yuv444p], %w[amount threshold thresh], &one { |f, o| Measuring.blackframe(f, o) })
    end
  end
end
