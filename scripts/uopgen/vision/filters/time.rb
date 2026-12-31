# frozen_string_literal: true
# Filters over time: the part of scripts/vision_ffmpeg_time.py that needs no operator of another part of the port.
require "fiddle"
require_relative "time_ops"

module UopGen
  module Vision
    module FFmpeg
      module Time_
        T = Text
        STUDIO = %w[yuv420p yuv422p yuv444p yuv440p].freeze
        FADED = [*ALL.reject { |f| f == "gray" }, *RGBA.keys, "yuva420p", "yuva422p", "yuva444p"].freeze
        TOP = { "top" => 0, "t" => 0, "0" => 0, "bottom" => 1, "b" => 1, "1" => 1 }.freeze
        MARK = %w[tff bff].freeze
        PARITY = { "tff" => "tff", "0" => "tff", "bff" => "bff", "1" => "bff", "auto" => nil, "-1" => nil }.freeze
        DEINT = { "all" => 0, "0" => 0, "interlaced" => 1, "1" => 1 }.freeze
        YADIF = { "send_frame" => 0, "0" => 0, "send_field" => 1, "1" => 1, "send_frame_nospatial" => 2, "2" => 2,
                  "send_field_nospatial" => 3, "3" => 3 }.freeze
        BWDIF = YADIF.select { |_, v| v < 2 }.freeze
        MODES = %w[merge drop_even drop_odd pad interleave_top interleave_bottom interlacex2 mergex2].freeze
        FLAGS = { "low_pass_filter" => 1, "vlpf" => 1, "complex_filter" => 2, "cvlpf" => 2, "exact_tb" => 0, "bypass_il" => 4,
                  "0" => 0 }.freeze
        OF_N = { "not" => 1, "mod" => 2, "eq" => 2, "gt" => 2, "gte" => 2, "lt" => 2, "lte" => 2, "between" => 3 }.freeze

        module_function

        def f32(x) = Vision.f32(x)

        def int(o, key, default, lo, hi) = FFmpeg.int_option(o, key, default, lo, hi)
        def float(o, key, default, lo, hi) = FFmpeg.float_option(o, key, default, lo, hi)
        def choice(o, key, default, names) = FFmpeg.choice(o, key, default, names)
        def switch(o, key, default) = T.switch(o.fetch(key, default)) ? 1 : 0

        def results(list) = list.size > 1 ? list : list[0]

        # The plane p of the first frame becomes these rows of the planes p of all, one below the other.
        def pick(fs, p, rows) = fs[0].on([p], "pick", others: fs.drop(1), rows: rows.to_a, cols: [-1])

        # --- windows

        def amplify(f, o)
          r = int(o, "radius", 2, 1, 63)
          raise Error, "the radius #{r}" if r > 16

          k = [["factor", 2], ["threshold", 10], ["tolerance", 0], ["low", 65_535], ["high", 65_535]]
              .to_h { |n, d| [n.to_sym, f32(float(o, n, d, 0, 65_535))] }
          k[:low], k[:high] = k[:low].to_i, k[:high].to_i
          fs = f.times((-r..r).to_a, repeat: false, first: r + 1, after: r, late: -r, least: 2 * r + 2)
          out, bits = fs[r], int(o, "planes", 7, 0, 15)
          before = out.fork
          out.sub.size.times do |p|
            next unless (bits >> p) & 1 == 1

            fs[r] = before
            fs[0].on([p], "amplify", others: fs.drop(1), **k)
            out.names[p] = fs[0].names[p]
          end
          out
        end

        def tmidequalizer(f, o)
          r = int(o, "radius", 5, 1, 127)
          raise Error, "the radius #{r}" if r > 16
          raise Error, "2^24 pixels or more, which ffmpeg counts in float" if f.w * f.h >= 2**24

          sigma = f32(f32(r) * f32(float(o, "sigma", 0.5, 0, 1)))
          s2 = f32(sigma * sigma)
          expf = Fiddle::Function.new(Fiddle.dlopen("libm.so.6")["expf"], [Fiddle::TYPE_FLOAT], Fiddle::TYPE_FLOAT)
          kernel = (0...r).map { |n| f32(-0.5 * (n + 1) * (n + 1) / s2) }.map { |e| expf.call(e) }
          # vf_tmidequalizer.c: a video of r frames or fewer ends on copies of its first frame
          fs = f.times((-r..r).to_a, least: r + 1)
          out, bits = fs[r], int(o, "planes", 15, 0, 15)
          before = out.fork
          out.sub.size.times do |p|
            next unless (bits >> p) & 1 == 1

            fs[r] = before
            fs[0].on([p], "tmidequalizer", others: fs.drop(1), kernel: kernel)
            out.names[p] = fs[0].names[p]
          end
          out
        end

        def atadenoise(f, o)
          n = int(o, "s", 9, 5, 129) | 1
          raise Error, "#{n} frames" if n > 33

          serial = choice(o, "a", "p", { "p" => 0, "0" => 0, "s" => 1, "1" => 1 })
          fs = f.times((-(n / 2)..(n / 2)).to_a, least: n / 2, end: n / 2) # behind the last frame it takes that one again
          out = fs[n / 2].fork
          f.sub.size.times do |p|
            a, b = [["a", 0.02, 0.3], ["b", 0.04, 5]].map { |k, d, most| f32(f32(f32(float(o, "#{p}#{k}", d, 0, most)) * 256) - 1).to_i }
            raise Error, "sigma" if float(o, "#{p}s", 32_767, 0, 32_767) != 32_767
            next unless (int(o, "p", 7, 0, 15) >> p) & 1 == 1
            raise Error, "a threshold of 0" if [a, b].min < 0

            fs[0].on([p], "atadenoise", others: fs.drop(1), thresholds: [a, b], serial: serial)
            out.names[p] = fs[0].names[p]
          end
          out
        end

        def deflicker(f, o)
          n = int(o, "size", 5, 2, 129)
          mode = choice(o, "mode", "am", { "am" => "am", "0" => "am", "hm" => "hm", "2" => "hm", "qm" => "qm", "3" => "qm" })
          return f if T.switch(o.fetch("bypass", "0"))
          raise Error, "#{f.w}x#{f.h}: sums of more than 31 bits" if 255 * f.w * f.h >= 2**31

          fs = f.times((0...n).to_a, least: n)
          fs[0].on([0], "deflicker", others: fs.drop(1), mode: mode)
          fs[0]
        end

        # --- by the number of the frame

        # A duration as ffmpeg writes one, of seconds only: [-]S[.m].
        def microseconds(text)
          raise Error, "the duration #{text}: only seconds" unless /\A\d+(\.\d*)?\z/.match?(text)

          whole, _, part = text.partition(".")
          whole.to_i * 1_000_000 + (part + "000000")[0, 6].to_i
        end

        def fade(f, o)
          kind = choice(o, "type", "in", { "in" => 0, "0" => 0, "out" => 1, "1" => 1 })
          start = int(o, "start_frame", 0, 0, 2**31 - 1)
          frames = int(o, "nb_frames", 25, 1, 2**31 - 1)
          alpha = switch(o, "alpha", "0") != 0
          rgba = T.colour(o.fetch("color", "black"))
          black = rgba == [0, 0, 0, 255]
          at, length = %w[start_time duration].map { |k| microseconds(o.fetch(k, "0")) }
          raise Error, "the alpha of #{f.fmt}: it would convert" if alpha && !f.comps.include?("a")
          if f.fmt == "gray" || f.comps.include?("x") || (!black && !f.comps.include?("r")) ||
             (alpha && !black && f.fmt.start_with?("yuva")) || (f.fmt == "gbrap" && !black && !alpha)
            raise Error, "it would convert #{f.fmt}"
          end
          raise Error, "frames of the full range: it depends on how they are named" if !f.comps.include?("r") && f.full

          step, per_second = 1, nil
          if at != 0 || length != 0
            raise Error, "by the time: the times of the frames are not known here" unless f.timing && f.view.empty?

            step, per_second = f.timing
            at, length = [at, length].map { |v| (Rational(v) * per_second / 1_000_000 + Rational(1, 2)).to_i } # halves up
            raise Error, "a duration of no tick" if length == 0 && microseconds(o.fetch("duration", "0")) != 0
          end
          # vf_fade.c: nothing before the frame `start` and the time `at`, from then on the factor grows
          first = [start, -(-at).div(step)].max
          base, per_frame = if length == 0
                              [start != 0 ? start : (at != 0 ? first : 0), (1 << 16) / frames]
                            else
                              [at != 0 ? at : (start != 0 ? first * step : 0), 65_535]
                            end
          if length != 0
            done = (base + length) / step + 1
            mul, over = step, length
          else
            done = base + frames + 1
            mul, over = 1, 1
          end
          done = [done, first].max
          raise Error, "a fade that ends at the frame #{done}" if done > 2**30 || done * mul * per_frame >= 2**62

          number = f.number
          f.flush
          studio = STUDIO.include?(f.fmt)
          rgb = f.comps.include?("r")
          packed = rgb && !%w[gbrp gbrap].include?(f.fmt)
          f.comps.chars.each_with_index do |c, p|
            # the alpha alone; the colours alone; or everything but the alpha, which the packed formats have among the others
            next unless alpha ? c == "a" : (rgb && !black ? c != "a" : c != "a" || packed)

            value, half = if rgb && !black && !alpha
                            [rgba["rgba".index(c)], 1 << 15]
                          elsif "uv".include?(c)
                            [128, 8_421_367 - 128 * 65_536]
                          else
                            [studio && !alpha ? 16 : 0, 1 << 15]
                          end
            out = f.name!
            f.node!("fade", [f.names[p], number], [out], first: first, done: done, step: mul, base: base, per: per_frame,
                                                         over: over, turn: kind, colour: value, half: half)
            f.names[p] = out
          end
          f
        end

        # --- interlaced video

        def deinterlace(name, modes, default, f, o)
          parity = choice(o, "parity", "auto", PARITY)
          mode = choice(o, "mode", default, modes)
          return f if choice(o, "deint", "all", DEINT) != 0 && !f.interlaced

          tff = (parity || f.interlaced || "tff") == "tff"
          raise Error, "#{f.w}x#{f.h}" if f.h < (name == "bwdif" ? 4 : 3) || f.w < 3

          fs = f.times([-1, 0, 1], least: name == "yadif" ? 1 : 2)
          out = Results.new
          alone = f.like[3] ? "inner" : "all"
          (1 + mode % 2).times do |second|
            g, prev = fs[1].fork, fs[0].fork
            f.sub.size.times do |p|
              if name == "w3fdif" # what it calls the first field is the other one
                g.on([p], name, others: [fs[second != 0 ? 2 : 0]], made: (second != 0) != tff ? 1 : 0,
                                complex: choice(o, "filter", "complex", { "simple" => 0, "0" => 0, "complex" => 1, "1" => 1 }))
                next
              end
              more = if name == "yadif"
                       { spatial: mode < 2 ? 1 : 0 }
                     else
                       { intra: f.edge.include?(second != 0 ? "last" : "first") ? alone : "none" }
                     end
              prev.on([p], name, others: fs.drop(1), made: (tff ? 1 : 0) ^ second, second: second, **more)
              g.names[p] = prev.names[p]
            end
            g.field = nil
            g.edges.add(second != 0 ? "last" : "first") if name == "bwdif" # the set of all frames of the graph
            out << g
          end
          results(out)
        end

        def kerndeint(f, o)
          threshold = int(o, "thresh", 10, 0, 255)
          order, how, two_way = %w[order map twoway].map { |k| switch(o, k, "0") }
          raise Error, "sharp" if switch(o, "sharp", "0") != 0 && how == 0

          fs = f.times([-1, 0])
          everywhere = f.edge.include?("first") || threshold == 0 ? 1 : 0
          f.sub.size.times do |p|
            fs[0].on([p], "kerndeint", others: fs.drop(1), made: order, threshold: threshold, two_way: two_way, all: everywhere,
                                       alone: f.edge.include?("first") ? 1 : 0, range: [16, p != 0 ? 240 : 235],
                                       color: how != 0 ? (p != 0 ? 128 : 235) : -1)
          end
          fs[0].field = nil
          fs[0].edges.add("first")
          fs[0]
        end

        def phase(f, o)
          mode = choice(o, "mode", "A", { "p" => nil, "0" => nil, "t" => 1, "1" => 1, "b" => 0, "2" => 0 })
          return f if mode.nil?

          fs = f.times([0, -1])
          f.sub.size.times do |p|
            h = f.size(p)[0]
            pick(fs, p, (0...h).map { |y| y % 2 == mode ? y + h : y })
          end
          fs[0]
        end

        # A frame of the height h whose even rows are those of fs[not upper], and the odd ones those of the other.
        def woven(fs, upper, h)
          f = fs[0]
          f.sub.each_with_index do |(_, sh), p|
            n = f.size(p)[0]
            rows = (0...-(-h >> sh)).to_a
            raise Error, "#{f.h} rows of #{f.fmt}" if rows[-1] / 2 >= n

            pick(fs, p, rows.map { |r| r / 2 + n * ((r % 2 != (upper ? 0 : 1)) ? 1 : 0) })
          end
          f.h = h
          f
        end

        # A frame of the even rows of the one and the odd rows of the other.
        def fields(fs, upper)
          fs[0].sub.size.times do |p|
            n = fs[0].size(p)[0]
            pick(fs, p, (0...n).map { |i| i.even? == upper ? i : i + n })
          end
          fs[0]
        end

        def marked(f, mark)
          f.field = mark
          f
        end

        def weave(f, o)
          first = choice(o, "first_field", "top", TOP)
          marked(woven(f.times([0, 1], repeat: false, step: 2, after: 1, least: 2), first == 0, 2 * f.h), MARK[first])
        end

        def doubleweave(f, o)
          first = choice(o, "first_field", "top", TOP)
          out = Results.new
          [0, 1].each do |i|
            g = woven(f.times([i, i + 1], repeat: false, step: 2, after: i + 1, least: 2), (first != 0) == (i != 0), 2 * f.h)
            out << marked(g, MARK[first])
          end
          out
        end

        def separatefields(f, _o)
          raise Error, "#{f.h} rows of #{f.fmt}" if f.h % (2 << f.sub[-1][1]) != 0

          second = f.interlaced == "tff" # the other field is first in a frame without a mark
          out = Results.new
          [!second, second].each do |start|
            g = f.fork
            f.sub.size.times { |p| g.on([p], "field", type: start ? "bottom" : "top") }
            g.h, g.field = f.h / 2, nil
            out << g
          end
          out
        end

        def interleaved(f, tff, lowpass, bypass)
          raise Error, "frames that are interlaced already" if bypass && f.interlaced

          fs = f.times([0, 1], repeat: false, step: 2, after: 1, least: 2)
          t = tff ? 1 : 0
          fs.each_with_index do |g, i|
            f.sub.size.times do |p|
              n, start = f.size(p)[0], t ^ i ^ 1
              if lowpass != 0 && n > 1
                g.on([p], "lowpass", first: start, complex: lowpass == 2 ? 1 : 0)
              else
                pick([g], p, n > 1 ? start.step(n - 1, 2) : [0])
              end
            end
          end
          f.sub.size.times do |p|
            n = f.size(p)[0]
            both = [0, 1].map { |i| (t ^ i ^ 1).step(n - 1, 2).size }
            pick(fs, p, (0...n).map { |i| i / 2 + both[0] * ((i % 2 != 1 - t) ? 1 : 0) })
          end
          marked(fs[0], tff ? "tff" : "bff")
        end

        def tinterlace(f, o)
          mode = choice(o, "mode", "merge", MODES.to_h { |n| [n, n] }.merge(MODES.each_with_index.to_h { |n, i| [i.to_s, n] }))
          flags = o.fetch("flags", "0").split("+", -1).map { |w| FLAGS[w] }
          raise Error, "flags=#{o['flags']}" if flags.include?(nil)

          if mode.start_with?("interleave")
            return interleaved(f, mode == "interleave_top", flags.select { |v| v < 4 }.max || 0, flags.include?(4))
          end
          if mode.start_with?("drop")
            odd = mode == "drop_odd" ? 1 : 0
            return f.times([odd], repeat: false, step: 2, after: 1, late: odd, least: 2)[0]
          end
          raise Error, "#{f.h} rows of #{f.fmt}" if %w[merge mergex2 pad].include?(mode) && f.h % 2 != 0 && f.sub[-1][1] != 0

          return marked(woven(f.times([0, 1], repeat: false, step: 2, after: 1, least: 2), true, 2 * f.h), "tff") if mode == "merge"

          out = Results.new
          if mode == "interlacex2"
            cur, after = f.times([0, 1], repeat: false, after: 1, least: 2)
            tff = f.interlaced == "tff"
            out << marked(cur.fork, tff ? "tff" : "bff")
            out << marked(fields([cur, after], !tff), tff ? "bff" : "tff")
            return out
          end
          [0, 1].each do |i|
            fs = f.times([i, i + 1], repeat: false, step: 2, after: i + 1, least: 2)
            if mode == "pad"
              fs[1] = fs[0].fork
              fs[1].lines.size.times { |p| FFmpeg.table_on([p == 0 ? (f.full ? 0 : 16) : 128] * 256, fs[1], p) }
            end
            out << woven(fs, i == 0, 2 * f.h)
            out[-1].field = "tff" if mode == "mergex2"
          end
          out
        end

        def interlace(f, o)
          tff = choice(o, "scan", "tff", { "tff" => true, "0" => true, "bff" => false, "1" => false })
          interleaved(f, tff, choice(o, "lowpass", "linear", { "off" => 0, "0" => 0, "linear" => 1, "1" => 1, "complex" => 2, "2" => 2 }), true)
        end

        def pattern_of(o)
          pattern = o.fetch("pattern", "23")
          raise Error, "the pattern #{pattern}" unless /\A\d+\z/.match?(pattern)

          pattern
        end

        def telecine(f, o)
          first = choice(o, "first_field", "top", TOP)
          pattern = pattern_of(o)
          frames, kept, n = [], nil, 0 # (the frame for one field, that for the other)
          while n == 0 || n % pattern.size != 0 || kept
            count = pattern[n % pattern.size].to_i
            if count != 0 && kept
              frames << [kept, n]
              count, kept = count - 1, nil
            end
            frames.concat([[n, n]] * (count / 2))
            kept = n if count.odd?
            n += 1
          end
          raise Error, "the pattern #{pattern}" if frames.empty? || n > 64

          out = Results.new
          frames.each do |a, b|
            fs = f.times([a, b], repeat: false, step: n, after: b)
            out << (a == b ? fs[0] : marked(fields(fs, first == 0), MARK[first]))
          end
          results(out)
        end

        # vf_detelecine.c, run on the numbers of the frames.
        def detelecine(f, o)
          first = choice(o, "first_field", "top", TOP)
          pattern = o.fetch("pattern", "23")
          raise Error, "the pattern #{pattern}" unless /\A\d+\z/.match?(pattern) && !pattern.include?("0")
          raise Error, "start_frame" if int(o, "start_frame", 0, 0, 13) != 0

          got_ = [] # (the frame for one field, that for the other, the frame that they come with)
          pos, skip, kept, n = 0, 0, nil, 0
          length = lambda do
            got = 0
            while got == 0 && pos < pattern.size
              got, pos = pattern[pos].to_i, pos + 1
            end
            pos %= pattern.size
            got
          end
          while n == 0 || pos != 0 || skip != 0 || kept
            raise Error, "the pattern #{pattern}" if n >= 64

            if skip >= 2
              skip -= 2
            elsif skip != 0
              kept, skip = n, 0
            else
              count = length.()
              if count == 1 && kept
                got_ << [kept, kept, n]
                count, kept = length.(), nil
              end
              if count != 0 && kept
                got_ << [n, kept, n]
                kept = count <= 2 ? n : nil
                count = [count - 3, 0].max
              elsif count != 0
                got_ << [n, n, n]
                kept = n if count == 1
                count = count >= 2 ? count - 2 : 0
              end
              count, kept = 0, nil if count == 1 && kept
              skip = count
            end
            n += 1
          end
          raise Error, "the pattern #{pattern}" if got_.empty?

          out = Results.new
          got_.each do |a, b, after|
            fs = f.times([a, b], repeat: false, step: n, after: after)
            out << (a == b ? fs[0] : fields(fs, first == 0))
          end
          results(out)
        end

        # --- other numbers of frames, and frames taken out

        def setpts(f, o)
          text = o.fetch("expr", "PTS").gsub(/\s/, "")
          return f if text == "PTS"

          how = if text == "PTS-STARTPTS"
                  "start"
                elsif ["N/FRAME_RATE/TB", "N/(FRAME_RATE*TB)"].include?(text)
                  "count"
                else
                  raise Error, "the expression #{text}: only PTS, PTS-STARTPTS, N/FRAME_RATE/TB"
                end
          raise Error, "behind select: PTS-STARTPTS leaves the gaps" if how == "start" && f.view.any? { |v| v.start_with?("select:") }

          if how == "count"
            raise Error, "the times of the frames are not known here" unless f.timing

            step, per_second = f.timing
            rate, base = Rational(per_second) / step, 1 / Rational(per_second)
            rate, base = rate.numerator.fdiv(rate.denominator), base.numerator.fdiv(base.denominator)
            if (0...(1 << 17)).any? { |n| t = (text.include?("/(") ? n / (rate * base) : n / rate / base).to_i; 2 * (t - n * step).abs >= step }
              raise Error, "cut off, this is not the time of every frame at this rate"
            end
          end
          f.reorder("setpts", how)
          f
        end

        def framestep(f, o)
          step = int(o, "step", 1, 1, 2**31 - 1)
          step > 1 ? f.times([0], repeat: false, step: step)[0] : f
        end

        def whole(text)
          raise Error, "the number #{text}" unless /\A\d+\z/.match?(text)

          text.to_i
        end

        def shuffleframes(f, o)
          to = o.fetch("mapping", "0").tr("|", " ").split.map { |t| whole(t) }
          raise Error, "the mapping #{o['mapping']}" if to.any? { |i| i < 0 || i >= to.size } || to.size > 64

          out = Results[*to.map { |i| f.times([i], repeat: false, step: to.size, after: to.size - 1)[0] }]
          results(out)
        end

        def untile(f, o)
          cols, x, rows = o.fetch("layout", "6x5").partition("x")
          cols, rows = whole(cols), whole(rows)
          raise Error, "the layout #{o['layout']}" unless cols * rows > 0 && cols * rows <= 256

          sw, sh = f.sub[-1]
          raise Error, "#{f.w}x#{f.h} is no multiple of #{cols}x#{rows}" if f.w % (cols << sw) != 0 || f.h % (rows << sh) != 0

          out = Results.new
          w, h = f.w / cols, f.h / rows
          (cols * rows).times do |i|
            g = f.fork
            g.lines.zip(f.sub) { |own, (a, b)| own << "crop #{(i / cols * h) >> b} #{(i % cols * w) >> a} #{h >> b} #{w >> a}" }
            g.w, g.h = w, h
            out << g
          end
          results(out)
        end

        def trim(f, o)
          raise Error, "times" unless (o.keys - %w[start_frame end_frame]).empty?

          first, last = [["start_frame", 0], ["end_frame", 2**31 - 1]].map { |k, d| o.key?(k) ? int(o, k, -1, -1, 2**31 - 1) : d }
          raise Error, "a frame number of -1" if first < 0 || last < 0

          f.reorder("trim", first, [first, last].max)
          f
        end

        def tpad(f, o)
          before, after = int(o, "start", 0, 0, 1024), int(o, "stop", 0, -1, 1024)
          modes = { "add" => "add", "0" => "add", "clone" => "clone", "1" => "clone" }
          start_mode, stop_mode = %w[start_mode stop_mode].map { |k| choice(o, k, "add", modes) }
          raise Error, "frames without end" if after < 0
          if (before != 0 && start_mode != "clone") || (after != 0 && stop_mode != "clone")
            raise Error, "frames of one colour: only mode=clone"
          end

          f.reorder("tpad", before, after)
          f
        end

        def loop_(f, o)
          times, size, start = int(o, "loop", 0, -1, 1024), int(o, "size", 0, 0, 32_767), int(o, "start", 0, -1, 2**31 - 1)
          raise Error, "a loop without end, or one by the time" if times < 0 || start < 0

          f.reorder("loop", times, size, [start - 1, 0].max) if times != 0 && size != 0
          f
        end

        def reverse(f, _o)
          f.reorder("reverse")
          f
        end

        def random(f, o)
          size, seed = int(o, "frames", 30, 2, 512), int(o, "seed", -1, -1, 2**32 - 1)
          raise Error, "without a seed the order is another one every time" if seed < 0

          f.reorder("random", seed, size)
          f
        end

        # For an expression of n that says which frames `select` keeps: [from which frame on it repeats, after how many frames].
        class Periodic
          def initialize(text)
            @text = text
            @pieces = text.scan(/\s*(\d+|[a-z]+|.)/).flatten
            @at, @head, @period = 0, 0, 1
          end

          def bad(more = "") = raise(Error, "the expression '#{@text}'#{more}")

          def take(*want)
            bad unless @at < @pieces.size && (want.empty? || want.include?(@pieces[@at]))

            @at += 1
            @pieces[@at - 1]
          end

          # "n", a number, or nil for what is some other periodic thing.
          def value
            v = term
            while @at < @pieces.size && %w[+ * -].include?(@pieces[@at])
              take
              other = term
              bad(": n alone does not repeat") if v == "n" || other == "n"
              v = nil
            end
            v
          end

          def term
            t = take
            return t if t == "n"
            return t.to_i if /\A\d+\z/.match?(t)

            if t == "("
              v = value
              take(")")
              return v
            end
            bad(": #{t}") unless OF_N.key?(t)

            take("(")
            args = [value]
            args << value while take(",", ")") == ","
            bad unless args.size == OF_N[t]
            if args.include?("n")
              others = args.drop(1)
              unless args[0] == "n" && others.all? { |a| a.is_a?(Integer) && a <= 4096 } && t != "not"
                bad(": what it says of n does not repeat")
              end
              if t == "mod"
                bad(": mod(n,0)") if others[0] == 0

                @period = @period.lcm(others[0])
              else
                @head = [@head, others.max + 1].max
              end
            end
            nil
          end

          def run
            bad if value == "n" || @at != @pieces.size

            [@head, @period]
          end
        end

        def select(f, o)
          raise Error, "more than one output" if int(o, "outputs", 1, 1, 2**31 - 1) != 1

          text = o.fetch("expr", "1")
          head, period = Periodic.new(text).run
          raise Error, "a period of #{period} frames" if period > 1024

          kept = T::Expression.new(text, ["n"])
          prefix, rest = [[0, head], [head, period]].map { |at, n| (at...(at + n)).select { |v| kept.call({ "n" => v.to_f }) != 0 }.map { |v| v - at } }
          f.reorder("select", head, period, prefix.join("."), rest.join("."))
          f
        end

        # A frame of each input in turn.
        def interleave(fs, _o)
          FFmpeg.alike(fs)
          Results[*fs.map(&:fork)]
        end

        def streamselect(fs, o)
          order = o.fetch("map", "").split
          raise Error, "6.1.1 aborts with more than one output, and makes none without a map" if order.size != 1
          raise Error, "the map #{o['map']}" if order.any? { |v| !/\A\d+\z/.match?(v) || v.to_i >= fs.size }

          FFmpeg.alike(fs)
          fs[order[0].to_i].fork
        end

        # --- other rates

        RATES = { "ntsc" => Rational(30_000, 1001), "pal" => Rational(25), "film" => Rational(24),
                  "ntsc_film" => Rational(24_000, 1001) }.freeze
        ROUND = { "zero" => "down", "0" => "down", "down" => "down", "2" => "down", "inf" => "up", "1" => "up", "up" => "up",
                  "3" => "up", "near" => "near", "5" => "near" }.freeze

        def rate(text, source)
          number = '\d+(\.\d{1,6})?'
          r = if text == "source_fps"
                source
              elsif RATES.key?(text)
                RATES[text]
              elsif Regexp.new("\\A#{number}(/#{number})?\\z").match?(text)
                top, _, below = text.partition("/")
                raise Error, "the rate #{text}" if !below.empty? && Rational(below) == 0

                Rational(top) / Rational(below.empty? ? "1" : below)
              else
                raise Error, "the rate #{text}"
              end
          raise Error, "the rate #{text}" unless r > 0 && r < (1 << 20) && [r.numerator, r.denominator].max < 2**31

          r
        end

        def source_rate(f)
          raise Error, "the times of the frames are not known here" if !f.timing || !f.view.empty?

          step, per_second = f.timing
          [step, Rational(per_second) / step]
        end

        def fps(f, o)
          raise Error, "start_time" if o.key?("start_time")

          rounding = choice(o, "round", "near", ROUND)
          ends = choice(o, "eof_action", "round", { "round" => rounding, "0" => rounding, "pass" => "up", "1" => "up" })
          _, source = source_rate(f)
          to = rate(o.fetch("fps", "25"), source)
          ratio = to / source
          f.reorder("fps", ratio.numerator, ratio.denominator, rounding, ends, to.numerator, to.denominator)
          f
        end

        # Output frame i is at i * s / r frames of the input: the frame before that, the one behind, or a mix of the two.
        def framerate(f, o)
          _, source = source_rate(f)
          to = rate(o.fetch("fps", "50"), source)
          ratio = to / source
          r, s = ratio.numerator, ratio.denominator
          raise Error, "from the rate #{source} to #{to}: the frames would repeat only after #{s}" if r > 64 || s > 64

          first, last = int(o, "interp_start", 15, 0, 255), int(o, "interp_end", 240, 0, 255)
          scene = float(o, "scene", 8.2, 0, 100)
          scd = choice(o, "flags", "scd", { "scd" => true, "scene_change_detect" => true, "1" => true, "0" => false })
          shape = f.sub.size.times.map { |p| f.size(p) }
          if f.h % (shape.size > 1 ? f.h / shape[-1][0] : 1) != 0
            raise Error, "an odd height, of which ffmpeg leaves the last row of chroma as it was"
          end
          raise Error, "a width below 32 with the scene score" if scd && f.w < 32

          plan = [] # of each frame: [the frame before, 128ths of the one behind that are mixed in, or 0 or 128 for one of the two]
          r.times do |i|
            k, m = (i * s).divmod(r)
            x, x8 = (2 * 128 * m + r) / (2 * r), (2 * 256 * m + r) / (2 * r)
            mix = x < 128 && x8 <= last && x > 0 && x8 >= first
            x, mix = 128 * (x > 64 ? 1 : 0), false if mix && !scd && scene == 0 # no score is below 0: the nearer of the two
            plan << [k, mix ? x : (x >= 128 || x8 > last ? 128 : 0)]
          end
          scored = plan.select { |_, x| x > 0 && x < 128 }.map(&:first).uniq.sort
          out = Results.new
          plan.each do |k, x|
            mixed = x > 0 && x < 128
            # the pair that was scored last: before the first one there is none, and two times the first frame differ by 0
            j = mixed ? (scored.map { |v| v - s } + scored).select { |n| n < k }.max || 0 : 0
            fs = f.times(mixed ? [k, k + 1, j, j + 1] : [k, k + 1], step: s, after: k, least: 2)
            unless mixed
              out << fs[x / 128]
              next
            end
            fs.each(&:flush)
            got = fs[0].fork
            got.sub.size.times do |p|
              name = got.name!
              inp = [fs[0].names[p], fs[1].names[p]] + (scd ? fs.map { |g| g.names[0] } : [])
              got.node!("framerate", inp, [name], factor: x, scene: scene.to_f)
              got.names[p] = name
            end
            out << got
          end
          results(out)
        end

        # mi_mode=dup or blend: made of the frame before and the one behind in 1024ths.
        def minterpolate(f, o)
          step, source = source_rate(f)
          mode = choice(o, "mi_mode", "mci", { "dup" => "dup", "0" => "dup", "blend" => "blend", "1" => "blend" })
          ratio = rate(o.fetch("fps", "60"), source) / source
          r, s = ratio.numerator, ratio.denominator
          raise Error, "from the rate #{source} to #{source * ratio}: the frames would repeat only after #{s}" if r > 64 || s > 64

          scd = choice(o, "scd", "fdiff", { "fdiff" => true, "1" => true, "none" => false, "0" => false }) && mode == "blend"
          threshold = float(o, "scd_threshold", 10, 0, 100)
          raise Error, "a width below 32 with the detection of changes of scene" if scd && f.w < 32

          out = Results.new
          r.times do |i|
            k, m = (i * s).divmod(r)
            ticks = (2 * i * 1024 * step * s + r) / (2 * r) # av_rescale: to the nearest, halves up
            alpha = m != 0 ? ((ticks - k * 1024 * step) / step).to_i : 0
            after = k + 1 + (m > 0 ? 1 : 0)
            if alpha == 0 || alpha == 1024 || mode == "dup"
              out << f.times([k + (alpha > 512 ? 1 : 0)], step: s, after: after, least: 3)[0]
              next
            end
            fs = f.times(scd ? [k, k + 1, k - 1] : [k, k + 1], step: s, after: after, least: 3)
            fs.each(&:flush)
            got = fs[0].fork
            got.sub.size.times do |p|
              name = got.name!
              inp = [fs[0].names[p], fs[1].names[p]] + (scd ? [fs[2].names[0], fs[0].names[0], fs[1].names[0]] : [])
              got.node!("minterpolate", inp, [name], alpha: alpha, threshold: threshold.to_f)
              got.names[p] = name
            end
            out << got
          end
          results(out)
        end

        # The lines of the file of fieldhint: [the frame of the top field, of the bottom one, the two letters behind].
        def hints(path)
          begin
            lines = File.read(path).split("\n", -1)
          rescue SystemCallError => e
            raise Error, "the file #{path}: #{e.message}"
          end
          lines.pop if lines[-1] == ""
          lines.reject { |l| l.start_with?("#", ";") }.map do |line|
            m = /\A\s*(-?[01]),\s*(-?[01])(?:\s+([-+=bt])(?:\s+([=bt]))?)?\s*\z/.match(line)
            unless m && line.size <= 1000
              raise Error, "the file #{path}: the line '#{line[0, 40]}' (frames -1, 0 or 1, a hint -=+bt and a field =bt)"
            end

            [m[1].to_i, m[2].to_i, m[3] || "=", m[4] || "="]
          end
        end

        def fieldhint(f, o)
          if choice(o, "mode", "absolute", { "absolute" => 0, "0" => 0, "relative" => 1, "1" => 1, "pattern" => 2, "2" => 2 }) != 2
            raise Error, "mode=absolute and relative end the video where the file does: only mode=pattern"
          end
          raise Error, "no hint file" unless o.key?("hint")

          list = hints(o["hint"])
          raise Error, "#{list.size} lines of hints, not from 1 to 32" unless list.size >= 1 && list.size <= 32

          heights = f.sub.size.times.map { |p| f.size(p)[0] }
          if heights.any?(&:odd?) || f.sub.any? { |_, sh| f.h & ((1 << sh) - 1) != 0 }
            raise Error, "an odd height of a plane, where ffmpeg reads behind the picture"
          end
          if list.any? { |h| h[2] == "+" }
            raise Error, "the hint +, which marks the frame as interlaced in the field order of the input"
          end

          out = Results.new
          list.each_with_index do |(top, bottom, hint, field), j|
            frames, rows = [j + top, j + bottom], [0, 1] # of the frame of each field, the row that it starts at
            [field, hint].each do |c|
              if c == "b"
                frames[0], rows[0] = frames[1], 1
              elsif c == "t"
                frames[1], rows[1] = frames[0], 0
              end
            end
            same = frames[0] == frames[1]
            fs = f.times(same ? frames[0, 1] : frames, step: list.size, after: j)
            heights.each_with_index do |n, p|
              straight = (0...n).map { |y| y - y % 2 + (y.even? ? rows[0] : rows[1]) }
              take = same ? straight : straight.each_with_index.map { |t, y| y.even? ? t : t + n }
              pick(fs, p, take) if !same || take != (0...n).to_a
            end
            out << (hint == "-" ? marked(fs[0], nil) : fs[0])
          end
          results(out)
        end

        # --- two videos

        def two(fs)
          raise Error, "two inputs" if fs.size != 2

          a, b = fs
          raise Error, "its inputs must be two videos (-i), not one that is split" if a.sources == b.sources

          FFmpeg.alike(fs)
          fs.each(&:flush)
          [a, b]
        end

        # A frame of the second video where the model's number is not 0, else of the first.
        def either(a, b)
          out = a.fork
          outs = out.names.map { out.name! }
          out.node!("either", [*a.names, *b.names, "n"], outs)
          out.names = outs
          out
        end

        def concat(fs, _o)
          a, b = two(fs)
          a.syncs << ["concat"]
          either(a, b)
        end

        # Frames `first` to `last` are the frame `replace` of the second input.
        def freezeframes(fs, o)
          first, last, replace = %w[first last replace].map { |k| int(o, k, 0, 0, 2**31 - 1) }
          raise Error, "two inputs" if fs.size != 2

          if fs[0].sources != fs[1].sources
            a, b = two(fs)
            a.syncs << ["freeze", first, last, replace]
            return either(a, b)
          end
          fs.each(&:flush)
          a, b = fs
          if [a.fmt, a.w, a.h, a.names, a.full, a.matrix] != [b.fmt, b.w, b.h, b.names, b.full, b.matrix]
            raise Error, "its inputs must be the same video (split), with no filter between"
          end
          out = a.fork
          out.reorder("freeze", first, last, replace)
          out
        end

        def lagfun(f, o)
          decay = f32(float(o, "decay", 0.95, 0, 1))
          bits = int(o, "planes", 15, 0, 15)
          ages = TimeOps.lagfun_table(decay)[0].size
          raise Error, "decay=#{decay}: more than 4096 ages of a pixel to tell apart" if ages > 4096

          f.sub.size.times do |p|
            next unless (bits >> p) & 1 == 1

            states = (1 + (ages > 1 ? 1 : 0) + (ages > 256 ? 1 : 0)).times.map { f.state(f.size(p)) }
            f.flush
            out = f.name!
            f.node!("lagfun", [f.names[p], *states.map(&:first)], [out, *states.map(&:last)], decay: decay)
            f.names[p] = out
          end
          f
        end

        def decimate(f, o)
          cycle = int(o, "cycle", 5, 2, 25)
          bx, by = %w[blockx blocky].map { |k| int(o, k, 32, 4, 512) }
          raise Error, "blockx and blocky must be powers of two" if bx & (bx - 1) != 0 || by & (by - 1) != 0
          if T.switch(o.fetch("ppsrc", "0")) || T.switch(o.fetch("mixed", "0"))
            raise Error, "ppsrc, or mixed (frames that are not at equal times)"
          end
          raise Error, "the times of the frames are not known here" unless f.timing

          sw, sh = f.sub[[1, f.sub.size - 1].min] # of the chroma, not of an alpha plane
          dup = float_text(float(o, "dupthresh", 1.1, 0, 100).to_f)
          sc = float_text(float(o, "scthresh", 15, 0, 100).to_f)
          by_content(f, "decimate", cycle, dup, sc, bx, by, T.switch(o.fetch("chroma", "1")) ? 1 : 0, sw, sh)
        end

        # --- frames kept by what is in them: the runner chooses them

        # The operation is done on the frames as they come in: the filters before it must not have changed them.
        def by_content(f, *op)
          f.flush
          fmt, w, h = f.first
          untouched = f.sub.size == 1 ? ["x"] : (0...f.sub.size).map { |p| "x#{p}" }
          if !f.view.empty? || !f.states.empty? || [f.fmt, f.w, f.h] != [fmt == "gray8" ? "gray" : fmt, w, h] || f.names != untouched
            raise Error, "behind a filter: it must be the first one that changes the video or takes frames out"
          end
          f.reorder(*op)
          f
        end

        def mpdecimate(f, o)
          hi, lo = [["hi", 12], ["lo", 5]].map { |k, n| int(o, k, 64 * n, -2**31, 2**31 - 1) }
          most, keep = int(o, "max", 0, -2**31, 2**31 - 1), int(o, "keep", 0, 0, 2**31 - 1)
          by_content(f, "mpdecimate", hi, lo, most, keep, float_text(f32(float(o, "frac", 0.33, 0, 1))))
        end

        # str() of Python's float, for a view
        def float_text(x) = x.to_s.sub(/\.0e/, "e")

        def thumbnail(f, o)
          by_content(f, "thumbnail", int(o, "n", 100, 2, 1000), %w[argb abgr].include?(f.fmt) ? 1 : 0)
        end
      end

      one_of = lambda do |name, formats, order, method = name|
        filter(name, formats, order, &one { |f, o| Time_.public_send(method, f, o) })
      end
      one_of.("amplify", PLANAR, %w[radius factor threshold tolerance low high planes])
      one_of.("tmidequalizer", ["gray", *P4, "yuva420p", "yuva422p", "yuva444p", "gbrp", "gbrap"], %w[radius sigma planes])
      one_of.("atadenoise", PLANAR, %w[0a 0b 1a 1b 2a 2b s p a 0s 1s 2s])
      one_of.("deflicker", ["gray", *P4, "yuva420p", "yuva422p", "yuva444p"], %w[size/s mode/m bypass])
      [["yadif", %w[mode parity deint], Time_::YADIF, "0"], ["bwdif", %w[mode parity deint], Time_::BWDIF, "1"],
       ["w3fdif", %w[filter mode parity deint], { "frame" => 0, "0" => 0, "field" => 1, "1" => 1 }, "1"]].each do |name, order, modes, default|
        filter(name, PLANAR, order, &one { |f, o| Time_.deinterlace(name, modes, default, f, o) })
      end
      one_of.("kerndeint", ["yuv420p"], %w[thresh map order sharp twoway])
      one_of.("phase", PLANAR, ["mode"])
      one_of.("weave", ALL, ["first_field"])
      one_of.("doubleweave", ALL, ["first_field"])
      one_of.("separatefields", ALL, [])
      one_of.("tinterlace", ["gray", *P4], %w[mode flags])
      one_of.("interlace", ["gray", *P4], %w[scan lowpass])
      one_of.("telecine", ALL, %w[first_field pattern])
      one_of.("detelecine", ALL, %w[first_field pattern start_frame])
      one_of.("framestep", ALL, ["step"])
      one_of.("setpts", ALL, ["expr"])
      one_of.("fade", Time_::FADED, %w[type/t start_frame/s nb_frames/n alpha start_time/st duration/d color/c])
      one_of.("shuffleframes", ALL, ["mapping"])
      one_of.("untile", ALL, ["layout"])
      one_of.("trim", ALL, %w[start end start_pts end_pts duration start_frame end_frame])
      one_of.("tpad", ALL, %w[start stop start_mode stop_mode])
      one_of.("loop", ALL, %w[loop size start], "loop_")
      one_of.("reverse", ALL, [])
      one_of.("random", ALL, %w[frames seed])
      one_of.("select", ALL, %w[expr/e outputs/n])
      filter("interleave", ALL, ["nb_inputs/n"]) { |fs, o| Time_.interleave(fs, o) }
      filter("streamselect", ALL, %w[inputs map]) { |fs, o| Time_.streamselect(fs, o) }
      one_of.("mpdecimate", [*P4, "yuva420p", "yuva422p", "yuva444p", "gbrp"], %w[max keep hi lo frac])
      one_of.("fps", ALL, %w[fps start_time round eof_action])
      one_of.("framerate", %w[yuv420p yuv422p yuv440p yuv444p], %w[fps interp_start interp_end scene flags])
      one_of.("minterpolate", ["gray", *P4, "yuva420p", "yuva422p", "yuva444p"], %w[fps mi_mode scd scd_threshold])
      one_of.("fieldhint", ["gray", *P4, "rgb24", "bgr24", "gbrp", "gbrap", "yuva420p", "yuva422p", "yuva444p"], %w[hint mode])
      one_of.("lagfun", PLANAR, %w[decay planes])
      one_of.("decimate", ["gray", *P4, "yuva420p", "yuva422p", "yuva444p"],
              %w[cycle dupthresh scthresh blockx blocky ppsrc chroma mixed])
      filter("concat", ALL, %w[n v a unsafe]) { |fs, o| Time_.concat(fs, o) }
      filter("freezeframes", ALL, %w[first last replace]) { |fs, o| Time_.freezeframes(fs, o) }
      one_of.("thumbnail", [*ALL.reject { |f| f == "gray" }, *RGBA.keys, "yuva420p", "yuva422p", "yuva444p"], ["n"])
    end
  end
end
