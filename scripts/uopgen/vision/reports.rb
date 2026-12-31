# frozen_string_literal: true
# What the measuring filters print (the Report classes of scripts/vision_ffmpeg_measure.py). Who runs a model hands the values
# of its states, after each frame, to Reports#frame: each a binary String, the image's bytes row after row.
require "json"
require_relative "ints"

module UopGen
  module Vision
    class Reports
      # As Python's json.dumps writes it, which is what the model's "report" property holds
      def self.json(v)
        case v
        when Hash then "{#{v.map { |k, x| "#{k.to_s.to_json}: #{json(x)}" }.join(', ')}}"
        when Array then "[#{v.map { |x| json(x) }.join(', ')}]"
        when Float
          return v.nan? ? "NaN" : (v > 0 ? "Infinity" : "-Infinity") unless v.finite?

          v.to_s.sub(/\.0e/, "e")
        else v.to_json
        end
      end

      module Num
        module_function

        def f32(x) = Vision.f32(x)
        def f32s(a) = a.pack("e*").unpack("e*")

        # printf's inf, -inf and nan, which Kernel#format writes otherwise
        def cfmt(text, *args)
          at = -1
          spec = text.gsub(/%(?!%)[-+ 0-9.]*[a-z]/) do |s|
            v = args[at += 1]
            next s unless v.is_a?(Float) && !v.finite?

            args[at] = v.nan? ? "nan" : (v > 0 ? "inf" : "-inf")
            s.sub(/\.\d+/, "").sub(/[a-z]\z/, "s")
          end
          Kernel.format(spec, *args)
        end

        def int32(bytes) = bytes.unpack("l<*")

        # 4 x W -> W numbers, the least byte in the first row
        def columns(bytes)
          w = bytes.bytesize / 4
          rows = (0...4).map { |k| bytes.byteslice(k * w, w).unpack("C*") }
          (0...w).map { |i| rows.map { |r| r[i] }.pack("C4").unpack1("l<") }
        end

        # C's `for ... total += v;` in float
        def running(values, start = 0.0) = values.reduce(start) { |t, v| f32(t + v) }
      end

      class Report
        include Num
        attr_reader :info, :said

        def initialize(info)
          @info, @said, @n = info, [], 0
        end

        def say(text) = @said << "[#{info['kind']} @ vision] #{text}"

        def frame(got)
          take(got, @n)
          @n += 1
        end

        # -> the lines, after the last frame.
        def finish
          summary if @n > 0
          said
        end

        def summary; end

        def pts(n) = n * info["step"]

        def time(ts)
          num, den = info["tb"]
          cfmt("%.6g", num.to_f / den * ts)
        end

        def db(mse, top) = mse != 0 ? 10 * Math.log10(top * top / mse) : Float::INFINITY

        def shown(each) = info["letters"].chars.zip(info["order"]).map { |c, p| yield(c, each[p]) }.join
      end

      class Psnr < Report
        def initialize(info)
          super
          sizes = info["planes"].map { |h, w| h * w }
          @weights = sizes.map { |s| s.to_f / sizes.sum }
          @top = @weights.sum(0) { |w| 255 * w }.round(half: :even)
          @total, @each, @least, @most = 0.0, [0.0] * sizes.size, Float::INFINITY, -Float::INFINITY
        end

        def take(got, _n)
          mse = 0.0
          info["planes"].each_with_index do |(h, w), p|
            one = int32(got[p]).sum.to_f / (w * h)
            @each[p] += one
            mse += one * @weights[p]
          end
          @total += mse
          @least, @most = [@least, mse].min, [@most, mse].max
        end

        def summary
          each = shown(@each) { |c, v| cfmt(" %s:%f", c.downcase, db(v / @n, 255)) }
          say(cfmt("PSNR#{each} average:%f min:%f max:%f", db(@total / @n, @top), db(@most, @top), db(@least, @top)))
        end
      end

      # identity, and msad (vf_identity.c).
      class Identity < Report
        def initialize(info)
          super
          @total, @each, @least, @most = 0.0, [0.0] * info["planes"].size, Float::INFINITY, -Float::INFINITY
        end

        def take(got, _n)
          score = 0.0
          info["planes"].each_with_index do |(h, w), p|
            one = int32(got[p]).sum.to_f / (w * h)
            one /= 255 if info["kind"] == "msad"
            @each[p] += one
            score += one
          end
          score /= info["planes"].size
          @total += score
          @least, @most = [@least, score].min, [@most, score].max
        end

        def summary
          each = shown(@each) { |c, v| cfmt(" %s:%f", c, v / @n) }
          say(cfmt("#{info['kind']}#{each} average:%f min:%f max:%f", @total / @n, @least, @most))
        end
      end

      class Ssim < Report
        def initialize(info)
          super
          sizes = info["planes"].map { |h, w| h * w }
          @weights = sizes.map { |s| s.to_f / sizes.sum }
          @total, @each = 0.0, [0.0] * sizes.size
        end

        def plane(four, h, w)
          bh = h / 4
          bw = w / 4
          s1, s2, ss, s12 = four.map do |bytes|
            (0...bh).map do |y|
              row = bytes.byteslice(y * 4 * bw, 4 * bw).unpack("C*")
              (0...bw).map { |x| (0...4).map { |k| row[k * bw + x] }.pack("C4").unpack1("l<") }
            end
          end.map do |v|
            v = v.each_cons(2).map { |a, b| a.zip(b).map { |p, q| p + q } }
            v.map { |r| r.each_cons(2).map { |p, q| p + q } }
          end
          c1 = (0.01 * 0.01 * 255 * 255 * 64 + 0.5).to_i
          c2 = (0.03 * 0.03 * 255 * 255 * 64 * 63 + 0.5).to_i
          rows = s1.size.times.map do |y|
            lanes = [0.0] * 4
            s1[y].size.times do |x|
              a = s1[y][x]
              b = s2[y][x]
              spread = ss[y][x] * 64 - a * a - b * b
              both = s12[y][x] * 64 - a * b
              over = f32(f32(2 * a * b + c1) * f32(2 * both + c2))
              under = f32(f32(a * a + b * b + c1) * f32(spread + c2))
              lanes[x % 4] += f32(over / under)
            end
            (lanes[0] + lanes[2]) + (lanes[1] + lanes[3])
          end
          rows.reduce(:+) / ((bw - 1) * (bh - 1))
        end

        def take(got, _n)
          all = 0.0
          info["planes"].each_with_index do |(h, w), p|
            one = plane(got[4 * p, 4], h, w)
            @each[p] += one
            all += @weights[p] * one
          end
          @total += all
        end

        def summary
          sdb = ->(v, of) { (of - v).abs > 1e-9 ? 10 * Math.log10(of.to_f / (of - v)) : Float::INFINITY }
          each = shown(@each) { |c, v| cfmt(" %s:%f (%f)", c, v / @n, sdb.(v, @n)) }
          say(cfmt("SSIM#{each} All:%f (%f)", @total / @n, sdb.(@total, @n)))
        end
      end

      class Blackdetect < Report
        def initialize(info)
          super
          num, den = info["tb"]
          @least = (info["d"] / (num.to_f / den)).to_i
          @start = nil
        end

        def black(to)
          return unless to - @start >= @least

          say("black_start:#{time(@start)} black_end:#{time(to)} black_duration:#{time(to - @start)}")
        end

        def take(got, n)
          ratio = int32(got[0]).sum.to_f / (info["w"] * info["h"])
          if ratio >= info["ratio"]
            @start ||= pts(n)
          elsif @start
            black(pts(n))
            @start = nil
          end
        end

        def summary
          black(pts(@n - 1)) if @start
        end
      end

      class Bbox < Report
        def take(got, n)
          rows = int32(got[0]).each_with_index.filter_map { |v, i| i if v != 0 }
          cols = columns(got[1]).each_with_index.filter_map { |v, i| i if v != 0 }
          text = "n:#{n} pts:#{pts(n)} pts_time:#{time(pts(n))}"
          unless rows.empty?
            x1, x2, y1, y2 = cols.first, cols.last, rows.first, rows.last
            w = x2 - x1 + 1
            h = y2 - y1 + 1
            text += " x1:#{x1} x2:#{x2} y1:#{y1} y2:#{y2} w:#{w} h:#{h} crop=#{w}:#{h}:#{x1}:#{y1} drawbox=#{x1}:#{y1}:#{w}:#{h}"
          end
          say(text)
        end
      end

      class Cropdetect < Report
        def initialize(info)
          super
          @number = -info["skip"]
          forget
        end

        def forget
          @x1, @y1, @x2, @y2 = info["w"] - 1, info["h"] - 1, 0, 0
        end

        # The first line from `at` on that is above the limit, after max_outliers more of them; `keep` if there is none.
        def find(mean, at, going, by, keep)
          outliers = 0
          last = at
          while going.(at)
            if mean[at] > @limit
              outliers += 1
              return last if outliers > info["outliers"]
            else
              last = at + by
            end
            at += by
          end
          keep
        end

        def take(got, n)
          i = info
          @number += 1
          return if @number <= 0

          if i["reset"] > 0 && i["reset"] < @number
            forget
            @number = 1
          end
          limit = f32(i["limit"])
          @limit = (limit < 1 ? f32(limit * 255) : limit).round(half: :even)
          rows = int32(got[0]).map { |v| v.div(i["w"] * i["of"]) }
          cols = columns(got[1]).map { |v| v.div(i["h"] * i["of"]) }
          @y1 = find(rows, 0, ->(y) { y < @y1 }, 1, @y1)
          @y2 = find(rows, i["h"] - 1, ->(y) { y > [@y2, @y1].max }, -1, @y2)
          @x1 = find(cols, 0, ->(x) { x < @x1 }, 1, @x1)
          @x2 = find(cols, i["w"] - 1, ->(x) { x > [@x2, @x1].max }, -1, @x2)
          x = (@x1 + 1) & ~1
          y = (@y1 + 1) & ~1
          w = @x2 - x + 1
          h = @y2 - y + 1
          to = i["round"] > 1 ? i["round"] : 16
          to *= 1 + to % 2
          cut = w.remainder(to)
          w -= cut
          x += ((cut / 2.0).to_i + 1) & ~1
          cut = h.remainder(to)
          h -= cut
          y += ((cut / 2.0).to_i + 1) & ~1
          num, den = i["tb"]
          say(cfmt("x1:%d x2:%d y1:%d y2:%d w:%d h:%d x:%d y:%d pts:%d t:%f limit:%f crop=%d:%d:%d:%d",
                   @x1, @x2, @y1, @y2, w, h, x, y, pts(n), pts(n) * (num.to_f / den), i["limit"], w, h, x, y))
        end
      end

      class Scdet < Report
        def initialize(info)
          super
          @last = 0.0
        end

        def take(got, n)
          score = 0.0
          if n > 0
            sad = got.sum { |rows| int32(rows).sum }
            mafd = sad * 100.0 / info["count"] / 256
            score = f32([[mafd, (mafd - @last).abs].min, 0].max.clamp(0, 100))
            @last = mafd
          end
          say(cfmt("lavfi.scd.score: %.3f, lavfi.scd.time: %s", score, time(pts(n)))) if score >= info["threshold"]
        end
      end

      class Freezedetect < Report
        def initialize(info)
          super
          @reference, @frozen = nil, false
        end

        def take(got, n)
          frozen = got[0].getbyte(0) != 0
          if @reference
            num, den = info["tb"]
            micro = (2 * (pts(n) - @reference) * num * 1_000_000 + den).div(2 * den)
            if micro >= info["duration"]
              say("lavfi.freezedetect.freeze_start: #{time(@reference)}") unless @frozen
              unless frozen
                say(cfmt("lavfi.freezedetect.freeze_duration: %.6g", micro * (1.0 / 1_000_000)))
                say("lavfi.freezedetect.freeze_end: #{time(pts(n))}")
              end
              @frozen = frozen
            end
          end
          @reference = pts(n) unless frozen
        end
      end

      class Vmafmotion < Report
        def initialize(info)
          super
          @total = 0.0
        end

        def take(got, n)
          @total += int32(got[0]).sum * 1.0 / (info["pixels"] << 7) if n > 0
        end

        def summary = say(cfmt("VMAF Motion avg: %.3f", @total / @n))
      end

      # vf_idet.c. The frame compared is the one before the one that arrives; the last one is compared with itself behind it.
      class Idet < Report
        def initialize(info)
          super
          @end_sums = nil
          @history, @kind = [3] * 4, 3
          @repeats, @single, @multi = [0] * 3, [0] * 4, [0] * 4
        end

        def compare(sums)
          alpha = [0, 0]
          gamma = [0, 0]
          delta = 0
          sums.each do |prev, after, own, change|
            own.size.times do |i|
              y = (2 + i) & 1
              alpha[y] += prev[i]
              alpha[y ^ 1] += after[i]
              gamma[y ^ 1] += 2 * change[i]
              delta += own[i]
            end
          end
          intl, prog, rep = %w[intl_thres prog_thres rep_thres].map { |k| f32(info[k]) }
          kind = if f32(alpha[0]) > f32(intl * f32(alpha[1])) then 0
                 elsif f32(alpha[1]) > f32(intl * f32(alpha[0])) then 1
                 elsif f32(alpha[1]) > f32(prog * f32(delta)) then 2
                 else 3
                 end
          repeat = f32(gamma[0]) > f32(rep * f32(gamma[1])) ? 1 : f32(gamma[1]) > f32(rep * f32(gamma[0])) ? 2 : 0
          @history = [kind, *@history[0...-1]]
          best = 3
          match = 0
          @history.each do |k|
            next if k == 3

            best = k if best == 3
            if k == best
              match += 1
            else
              match = 0
              break
            end
          end
          if @kind == 3
            @kind = best if match > 0
          elsif match > 2
            @kind = best
          end
          @repeats[repeat] += 1
          @single[kind] += 1
          @multi[@kind] += 1
        end

        def take(got, n)
          rows = got.zip(info["heights"]).map { |v, h| int32(v).each_slice(7).to_a.first(h - 4).transpose }
          compare(rows.map { |r| r[0, 4] }) if n > 0
          @end_sums = rows.map { |r| [r[4], r[5], r[5], r[6]] }
        end

        def summary
          compare(@end_sums)
          say(cfmt("Repeated Fields: Neither:%6d Top:%6d Bottom:%6d", *@repeats))
          [["Single", @single], ["Multi", @multi]].each do |name, c|
            say(cfmt("%s frame detection: TFF:%6d BFF:%6d Progressive:%6d Undetermined:%6d", name, *c))
          end
        end
      end

      class Siti < Report
        def initialize(info)
          super
          @before = nil
          @sum, @most, @least = [0.0, 0.0], [0.0, 0.0], [nil, nil]
        end

        def deviation(v)
          v = f32s(v)
          mean = v.reduce(0.0, :+) / v.size
          off = f32s(v.map { |x| x - mean })
          squares = f32s(off.map { |x| x * x })
          f32(Math.sqrt(squares.reduce(0.0, :+) / v.size))
        end

        def take(got, n)
          h, w = info["size"]
          v = got[0].unpack("C*")
          bytes = got[1].unpack("C*")
          per = 3 * (w - 2)
          si = deviation((0...(h - 2)).flat_map do |y|
            (0...(w - 2)).map do |x|
              Math.sqrt(bytes[y * per + x] | bytes[y * per + (w - 2) + x] << 8 | bytes[y * per + 2 * (w - 2) + x] << 16)
            end
          end)
          ti = deviation(n > 0 ? v.zip(@before).map { |a, b| a - b } : [0] * v.size)
          @before = v
          [si, ti].each_with_index do |one, k|
            @sum[k] = f32(@sum[k] + one)
            @most[k] = [@most[k], one].max
            @least[k] = n > 0 ? [@least[k], one].min : one
          end
        end

        def summary
          text = "SITI Summary:\nTotal frames: #{@n}\n"
          %w[Spatial Temporal].each_with_index do |name, k|
            text += cfmt("\n%s Information:\nAverage: %f\nMax: %f\nMin: %f\n", name, f32(@sum[k] / f32(@n)), @most[k], @least[k])
          end
          say(text.sub(/\n+\z/, ""))
        end
      end

      class Mean < Report
        def initialize(info)
          super
          @total = 0.0
        end

        # %.7f of a mean; a NaN is the one of 0/0 in C, whose sign bit is set.
        def mean(text)
          v = @total / @n
          "#{text} mean: #{v.nan? ? '-nan' : cfmt('%.7f', v)}"
        end
      end

      class Blurdetect < Mean
        DX = [1, 1, 1, 0].freeze # 45 up, 45 down, horizontal, vertical
        DY = [-1, 1, 0, 1].freeze

        # vf_blurdetect.c's edge_width of one pixel
        def width(src, h, w, y, x, way)
          dx = DX[way]
          dy = DY[way]
          at = ->(i, j) { src[i.clamp(0, h - 1) * w + j.clamp(0, w - 1)] }
          by = y - dy
          bx = x - dx
          sign = src[y * w + x] > (by >= 0 && by < h && bx >= 0 && bx < w ? src[by * w + bx] : 0) ? 1 : -1
          total = 0
          gone = false
          [-1, 1].each do |side|
            found = info["radius"]
            info["radius"].times do |k|
              y1 = y + side * k * dy
              x1 = x + side * k * dx
              y2 = y1 + side * dy
              x2 = x1 + side * dx
              if x2 < 0 || x2 >= w || y2 < 0 || y2 >= h
                gone = true
                break
              end
              step = (at.(y1, x1) - at.(y2, x2)) * sign
              if side < 0 ? step <= 0 : step >= 0
                found = k
                break
              end
            end
            total += found
          end
          return 0.0 if gone

          way < 2 ? f32(total * 0.7) : total.to_f
        end

        def take(got, _n)
          h, w = info["size"]
          soft, edges, way = got.map { |v| v.unpack("C*") }
          bw = info["bw"]
          bh = info["bh"]
          sums = {}
          (h / bh * bh).times do |y|
            (w / bw * bw).times do |x|
              next if edges[y * w + x] == 0

              wd = width(soft, h, w, y, x, way[y * w + x])
              next unless wd > 0.001

              s = sums[y / bh * (w / bw) + x / bw] ||= [0.0, 0]
              s[0] += wd
              s[1] += 1
            end
          end
          blocks = sums.sort.filter_map { |_, (total, count)| f32(total / count) if total >= 2 }.sort
          count = f32(f32(blocks.size) * f32(info["pct"] / 100.0)).ceil
          blur = count > 0 ? f32(running(blocks.first(count)) / f32(count)) : Float::NAN
          @total += blur
        end

        def summary = say(mean("blur"))
      end

      class Blockdetect < Mean
        def initialize(info)
          super
          @grad = [0.0] * info["size"] # one buffer for all planes of all frames, whose sums go on
        end

        # The loop over the periods over the places `at`, the line of place i being at i * stride.
        def periods(at, stride, ret)
          g = @grad
          (info["least"]..info["most"]).each do |period|
            on, off = at.partition { |i| i % period == period - 1 }
            next if on.empty? || off.empty?

            block = running(on.map { |i| [g[i * stride], g[(i + 1) * stride], g[(i - 1) * stride]].max })
            rest = running(off.map { |i| g[i * stride] })
            temp = f32(f32(block / f32(on.size)) / f32(rest / f32(off.size)))
            ret = temp unless ret > temp
          end
          ret
        end

        # The step to the next over the steps around, of the place k of a line of n pixels read by `line`
        def measure(k, &line)
          d = ->(i) { (line.(i + 1) - line.(i)).abs }
          around = [1, 2, 3, -1, -2, -3].sum { |s| d.(k + s) }
          f32(f32(d.(k)) / f32([around, 1].max))
        end

        def plane(src, h, w)
          g = @grad
          ret = 0.0
          if w > 7 && h > 1
            got = (1...h).map { |y| (3...(w - 4)).map { |x| measure(x) { |i| src[y * w + i] } } }
            got.each_with_index { |r, y| r.each_with_index { |v, x| g[(y + 1) * w + 3 + x] = v } }
            got.each { |r| r.each_with_index { |v, x| g[3 + x] = f32(g[3 + x] + v) } }
            ret = periods((3...(w - 4)).to_a, 1, ret)
          end
          if h > 7 && w > 1
            got = (3...(h - 4)).map { |y| (1...w).map { |x| measure(y) { |i| src[i * w + x] } } }
            got.each_with_index { |r, y| r.each_with_index { |v, x| g[(y + 3) * w + 1 + x] = v } }
            got.each_with_index { |r, y| g[(y + 3) * w] = running(r, g[(y + 3) * w]) }
            ret = periods((3...(h - 4)).to_a, w, ret)
          end
          ret
        end

        def take(got, _n)
          block = 0.0
          got.zip(info["planes"]) { |v, (h, w)| block = f32(block + plane(v.unpack("C*"), h, w)) }
          @total += f32(block / f32(got.size))
        end

        def summary = say(mean("block"))
      end

      class Blackframe < Report
        # (letter, whether a key frame) of each frame: who runs the model sets it
        attr_accessor :types

        def initialize(info)
          super
          @types, @key = nil, 0
        end

        def take(got, n)
          raise Error, "blackframe: the types of the pictures are not known" unless types && n < types.size

          kind, key = types[n]
          @key = n if key
          part = (int32(got[0]).sum * 100).div(info["w"] * info["h"])
          return unless part >= info["amount"]

          num, den = info["tb"]
          say(cfmt("frame:%d pblack:%d pts:%d t:%f type:%s last_keyframe:%d", n, part, pts(n), pts(n) * (num.to_f / den), kind, @key))
        end
      end

      class Corr < Report
        def initialize(info)
          super
          @total, @each, @least, @most = 0.0, [0.0] * info["planes"].size, Float::INFINITY, -Float::INFINITY
        end

        def take(got, _n)
          k = info["planes"].size
          score = 0.0
          scale = f32(1.0 / f32(255))
          k.times do |c|
            x, y = [got[c], got[k + c]].map do |bytes|
              v = bytes.unpack("C*")
              m = f32(scale.to_f * (v.sum.to_f / v.size))
              f32s(f32s(v.map { |p| scale * p }).map { |p| p - m })
            end
            both, xx, yy = [[x, y], [x, x], [y, y]].map { |a, b| running(f32s(a.zip(b).map { |p, q| p * q })) }
            q = f32(Math.sqrt(f32(xx * yy)))
            one = q > 0 ? f32(both / q).clamp(-1.0, 1.0) : (xx == yy ? 1.0 : 0.0)
            score += one
            @each[c] += one
          end
          score /= k
          @total += score
          @least, @most = [@least, score].min, [@most, score].max
        end

        def summary
          each = shown(@each) { |c, v| cfmt(" %s:%f", c, v / @n) }
          say(cfmt("corr#{each} average:%f min:%f max:%f", @total / @n, @least, @most))
        end
      end

      class Vif < Report
        # vf_vif.c's four filters
        TAPS = [
          "0.00745626912 0.0142655009 0.0250313189 0.0402820669 0.0594526194 0.0804751068 0.0999041125 0.113746084 0.118773937 " \
          "0.113746084 0.0999041125 0.0804751068 0.0594526194 0.0402820669 0.0250313189 0.0142655009 0.00745626912",
          "0.0189780835 0.0558981746 0.120920904 0.192116052 0.224173605 0.192116052 0.120920904 0.0558981746 0.0189780835",
          "0.054488685 0.244201347 0.402619958 0.244201347 0.054488685",
          "0.166378498 0.667243004 0.166378498"
        ].map { |t| t.split.map { |v| Vision.f32(v.to_f) } }.freeze
        # glibc's log2f (e_log2f.c, its table and polynomial)
        INVC = %w[0x1.661ec79f8f3bep+0 0x1.571ed4aaf883dp+0 0x1.49539f0f010bp+0 0x1.3c995b0b80385p+0 0x1.30d190c8864a5p+0
                  0x1.25e227b0b8eap+0 0x1.1bb4a4a1a343fp+0 0x1.12358f08ae5bap+0 0x1.0953f419900a7p+0 0x1p+0 0x1.e608cfd9a47acp-1
                  0x1.ca4b31f026aap-1 0x1.b2036576afce6p-1 0x1.9c2d163a1aa2dp-1 0x1.886e6037841edp-1 0x1.767dcf5534862p-1]
               .map { |v| Float(v) }.freeze
        LOGC = %w[-0x1.efec65b963019p-2 -0x1.b0b6832d4fca4p-2 -0x1.7418b0a1fb77bp-2 -0x1.39de91a6dcf7bp-2 -0x1.01d9bf3f2b631p-2
                  -0x1.97c1d1b3b7afp-3 -0x1.2f9e393af3c9fp-3 -0x1.960cbbf788d5cp-4 -0x1.a6f9db6475fcep-5 0x0p+0
                  0x1.338ca9f24f53dp-4 0x1.476a9543891bap-3 0x1.e840b4ac4e4d2p-3 0x1.40645f0c6651cp-2 0x1.88e9c2c1b9ff8p-2
                  0x1.ce0a44eb17bccp-2].map { |v| Float(v) }.freeze
        POLY = %w[-0x1.712b6f70a7e4dp-2 0x1.ecabf496832ep-2 -0x1.715479ffae3dep-1 0x1.715475f35c8b8p0].map { |v| Float(v) }.freeze

        def initialize(info)
          super
          @total, @least, @most = [0.0] * 4, [Float::INFINITY] * 4, [-Float::INFINITY] * 4
        end

        # Of a float32 number that is normal and above 0.
        def log2f(x)
          ix = [x].pack("e").unpack1("L<")
          return 0.0 if ix == 0x3f800000

          tmp = ix - 0x3f330000
          i = (tmp >> 19) & 15
          r = [(ix - (tmp & ~0x7fffff)) & 0xffffffff].pack("L<").unpack1("e") * INVC[i] - 1
          r2 = r * r
          y = POLY[0] * r2 + (POLY[1] * r + POLY[2])
          f32(y * r2 + (POLY[3] * r + (LOGC[i] + (tmp >> 23))))
        end

        # vif_filter1d: along the columns, then along the rows, each sum from the first tap on. x: an Array of rows
        def blurred(x, taps)
          2.times do
            n = x.size
            half = taps.size / 2
            at = (-half...(n + half)).map { |i| i.abs >= n ? 2 * n - i.abs - 1 : i.abs }
            x = (0...n).map do |y|
              total = [0.0] * x[0].size
              taps.each_with_index do |c, k|
                term = f32s(x[at[k + y]].map { |v| c * v })
                total = f32s(total.zip(term).map { |a, b| a + b })
              end
              total
            end.transpose
          end
          x
        end

        def scores(ref, main)
          eps = f32(1e-10)
          largest = Float::EPSILON * 2**29 # of float32
          times = ->(a, b) { a.zip(b).map { |p, q| f32s(p.zip(q).map { |v, w| v * w }) } }
          TAPS.each_with_index.map do |taps, scale|
            if scale > 0
              h = ref.size
              w = ref[0].size
              ref, main = [ref, main].map do |v|
                b = blurred(v, taps)
                (0...(h / 2)).map { |y| (0...(w / 2)).map { |x| b[2 * y][2 * x] } }
              end
            end
            mu1 = blurred(ref, taps)
            mu2 = blurred(main, taps)
            b11 = blurred(times.(ref, ref), taps)
            b22 = blurred(times.(main, main), taps)
            b12 = blurred(times.(ref, main), taps)
            num = 0.0
            den = 0.0
            mu1.size.times do |y|
              nrow = 0.0
              drow = 0.0
              mu1[y].size.times do |x|
                m1 = mu1[y][x]
                m2 = mu2[y][x]
                s1 = [f32(b11[y][x] - f32(m1 * m1)), 0.0].max
                s2 = [f32(b22[y][x] - f32(m2 * m2)), 0.0].max
                s12 = [f32(b12[y][x] - f32(m1 * m2)), 0.0].max
                g = f32(s12 / f32(s1 + eps))
                sv = f32(s2 - f32(g * s12))
                if s1 < eps
                  g = 0.0
                  sv = s2
                  s1 = 0.0
                end
                if s2 < eps
                  g = 0.0
                  sv = 0.0
                end
                if g < 0
                  sv = s2
                  g = 0.0
                end
                sv = [sv, eps].max
                g = [g, 100.0].min
                nv = log2f(f32(1.0 + f32(f32(f32(g * g) * s1) / f32(sv + 2.0))))
                dv = log2f(f32(1.0 + f32(s1 / 2.0)))
                nrow = x == 0 ? nv : f32(nrow + nv)
                drow = x == 0 ? dv : f32(drow + dv)
              end
              num = y == 0 ? nrow : f32(num + nrow)
              den = y == 0 ? drow : f32(den + drow)
            end
            den <= largest ? 1.0 : f32(num / den)
          end
        end

        def take(got, _n)
          h, w = info["planes"][0]
          main, ref = [got[0], got[1]].map { |b| b.unpack("C*").map { |v| v - 128.0 }.each_slice(w).first(h) }
          scores(ref, main).each_with_index do |score, i|
            @total[i] += score
            @least[i] = [@least[i], score].min
            @most[i] = [@most[i], score].max
          end
        end

        def summary
          4.times do |i|
            say(cfmt("VIF scale=%d average:%f min:%f: max:%f", i, @total[i] / @n, @least[i], @most[i]))
          end
        end
      end

      KINDS = { "psnr" => Psnr, "identity" => Identity, "msad" => Identity, "ssim" => Ssim, "blackdetect" => Blackdetect,
                "bbox" => Bbox, "cropdetect" => Cropdetect, "scdet" => Scdet, "freezedetect" => Freezedetect,
                "vmafmotion" => Vmafmotion, "corr" => Corr, "vif" => Vif, "idet" => Idet, "siti" => Siti,
                "blurdetect" => Blurdetect, "blockdetect" => Blockdetect, "blackframe" => Blackframe }.freeze

      # text: the model's "report" property. After each frame `frame` with the values of its states; after the last one `finish`.
      def initialize(text)
        @all = [] # [report, [[first state, how many]]]
        JSON.parse(text || "[]").each do |e|
          if e["kind"] == "more"
            @all[-1][1] << [e["at"], e["n"]]
          else
            @all << [KINDS.fetch(e["kind"]).new(e), [[e["at"], e["n"]]]]
          end
        end
      end

      def empty? = @all.empty?

      # Those that print the types of the pictures
      def typed = @all.map(&:first).grep(Blackframe)

      def frame(states) = @all.each { |report, where| report.frame(where.flat_map { |at, n| states[at, n] }) }

      def finish = @all.flat_map { |report, _| report.finish }
    end
  end
end
