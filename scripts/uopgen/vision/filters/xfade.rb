# frozen_string_literal: true
# `xfade` (scripts/vision_filters_xfade.py and _xfade of scripts/vision_ffmpeg_time.py): what vf_xfade.c computes for 8 bits,
# in float32 and in the order of its operations. The inputs are the planes of a frame of the first video, those of one of the
# second, and the number of the frame.
require "fiddle"
require_relative "options"

module UopGen
  module Vision
    module Ops
      # Functions of float32 in the C library: Ruby's Math is of doubles, and may round otherwise.
      module Libm
        HANDLE = Fiddle.dlopen("libm.so.6")

        { sinf: 1, cosf: 1, atan2f: 2, hypotf: 2, powf: 2, logf: 1 }.each do |name, n|
          f = Fiddle::Function.new(HANDLE[name.to_s], [Fiddle::TYPE_FLOAT] * n, Fiddle::TYPE_FLOAT)
          define_singleton_method(name) { |*x| f.call(*x) }
        end
      end

      # The transitions, on the planes va of the first video and vb of the second; p: the progress of each frame, k: which.
      class Xfade
        WIPES = %w[wipeleft wiperight wipeup wipedown wipetl wipetr wipebl wipebr].freeze
        MOVES = %w[slide cover reveal].product(%w[left right up down]).map(&:join).freeze
        SMOOTH = %w[smoothleft smoothright smoothup smoothdown vertopen vertclose horzopen horzclose diagtl diagtr diagbl diagbr
                    circleopen circleclose radial].freeze
        SLICES = %w[hlslice hrslice vuslice vdslice].freeze
        WINDS = %w[hlwind hrwind vuwind vdwind].freeze
        TRANSITIONS = [*WIPES, *MOVES, *SMOOTH, *SLICES, *WINDS, "fade", "fadeblack", "fadewhite", "fadegrays", "distance",
                       "dissolve", "pixelize", "circlecrop", "rectcrop", "squeezeh", "squeezev", "hblur", "zoomin", "fadefast",
                       "fadeslow"].freeze

        def self.f(x) = Vision.f32(x)

        # Whether vf_xfade.c reads past a frame's row or last row at this progress.
        def self.reads_outside(name, progress, size)
          h, w = size
          return false unless %w[slideleft slideup revealleft revealup].include?(name)

          n = name.end_with?("left") ? w : h
          progress.any? { |p| f(f(-p) * n).to_i == -n }
        end

        def self.spread(g, v, size) = g.pick(g.pick(v, 2, [0] * size[0]), 3, [0] * size[1])

        # The number of the frame, as an image of one pixel.
        def self.number(g, number)
          n = nil
          4.times do |i|
            byte = g.mul(g.long(g.pick(number, 3, [i])), 1 << (8 * i))
            n = n.nil? ? byte : g.add(n, byte)
          end
          g.short(g.clamp(n, 0, 2**31 - 1))
        end

        def initialize(g, size, progress, k, va, vb, rgb)
          @g, @h, @w = g, *size
          @p = progress.map { |v| f(v) }
          @k, @va, @vb, @rgb = k, va, vb, rgb
        end

        attr_reader :g, :h, :w, :p, :k, :va, :vb, :rgb

        def f(x) = Vision.f32(x)

        def scalar(values, dtype = nil)
          dtype ||= values[0].is_a?(Integer) ? nil : :float32
          Xfade.spread(g, dtype ? g.real_table(values, k, dtype) : g.table(values, k), [h, w])
        end

        # values[frame][place]: an image whose rows (axis 2) or columns (3) have this frame's value of each.
        def along(values, axis)
          n = values[0].size
          place = axis == 2 ? g.rows((0...h).to_a, w) : g.cols((0...w).to_a, h)
          raise "xfade: size" unless n == (axis == 2 ? h : w)

          at = g.add(g.mul(Xfade.spread(g, k, [h, w]), n), place)
          g.table(values.flatten, at)
        end

        def smoothstep(t)
          t = t.clip(0, 1)
          t * t * (t * 2.0).rsub(3.0)
        end

        def mix(a, b, m) = a * m + b * (m.is_a?(Numeric) ? 1.0 - m : m.rsub(1.0))

        # smoothstep(e0, e1, x) of float32, on numbers.
        def edge(e0, e1, x)
          t = f(f(x - f(e0)) / f(f(e1) - f(e0))).clamp(0.0, 1.0)
          f(f(t * t) * f(3.0 - f(2.0 * t)))
        end

        def plane_of = Array.new(h) { |y| Array.new(w) { |x| yield x, y } }

        # For the transitions that mix by smoothstep(0, 1, pos - f(progress)): [pos, f, whether A is mixed in first].
        def position(name)
          wf = w.to_f
          hf = h.to_f
          twice = ->(q) { f(q * 2.0) }
          case name
          when "smoothleft" then [plane_of { |x, _| f(1.0 + f(x / wf)) }, twice, false]
          when "smoothright" then [plane_of { |x, _| f(1.0 + f(f(wf - 1.0 - x) / wf)) }, twice, false]
          when "smoothup" then [plane_of { |_, y| f(1.0 + f(y / hf)) }, twice, false]
          when "smoothdown" then [plane_of { |_, y| f(1.0 + f(f(hf - 1.0 - y) / hf)) }, twice, false]
          when "vertopen", "vertclose", "horzopen", "horzclose"
            vert = name.start_with?("vert")
            half = (vert ? w / 2 : h / 2).to_f
            raise Error, "xfade: #{name} of a frame one pixel across" if half == 0

            open = name.end_with?("open")
            pos = plane_of do |x, y|
              d = f(f((vert ? x : y) - half) / half).abs
              f(open ? 2.0 - d : 1.0 + d)
            end
            [pos, twice, false]
          when /\Adiag/
            pos = plane_of do |x, y|
              xx = name.end_with?("l") ? f(x / wf) : f(f(wf - 1.0 - x) / wf)
              yy = name[4] == "t" ? y.to_f : f(hf - 1.0 - y)
              f(1.0 + f(f(xx * yy) / hf))
            end
            [pos, twice, false]
          when "circleopen", "circleclose"
            z = Libm.hypotf((w / 2).to_f, (h / 2).to_f)
            pos = plane_of { |x, y| f(Libm.hypotf((x - w / 2).to_f, (y - h / 2).to_f) / z) }
            return [pos, ->(q) { -f(f(q - 0.5) * 3.0) }, true] if name == "circleopen"

            [pos, ->(q) { -f(f(f(1.0 - q) - 0.5) * 3.0) }, false]
          else raise Error, name
          end
        end

        def mask(cond, i, j) = i.zip(j).map { |v, b| g.where("Greater", cond, 0, b, v) } # j where cond > 0, else i

        def mixed(m) = va.zip(vb).map { |a, b| mix(g.real(a), g.real(b), m).byte }

        def black = rgb ? [0, 0, 0, 255] : [0, 127, 127, 255]

        def white = rgb ? [255] * 4 : [255, 127, 127, 255]

        def make(name)
          # made for every transition, also those that do not use them
          @cols = g.cols((0...w).to_a, h)
          @rows = g.rows((0...h).to_a, w)
          case name
          when "fade" then mixed(scalar(p))
          when *WIPES then wipe(name)
          when *MOVES then move(name)
          when *SMOOTH then smooth(name)
          when *SLICES then slice(name)
          when *WINDS then wind(name)
          when "fadeblack", "fadewhite" then fadecolor(name)
          when "fadefast", "fadeslow" then fadepower(name)
          when "squeezeh", "squeezev" then squeeze(name)
          else send(name)
          end
        end

        def wipe(name)
          x = @cols
          y = @rows
          wa = p.map { |q| f(q * w).to_i }
          ha = p.map { |q| f(q * h).to_i }
          wb = p.map { |q| f(w.to_f * f(1.0 - q)).to_i }
          hb = p.map { |q| f(h.to_f * f(1.0 - q)).to_i }
          over = ->(v, z) { g.where("Greater", v, scalar(z), 1, 0) } # v > z
          upto = ->(v, z) { g.add(g.mul(over.(v, z), -1), 1) }
          case name
          when "wipeleft" then mask(over.(x, wa), va, vb)
          when "wiperight" then mask(over.(x, wb), vb, va)
          when "wipeup" then mask(over.(y, ha), va, vb)
          when "wipedown" then mask(over.(y, hb), vb, va)
          when "wipetl" then a = upto.(y, ha); mask(g.mul(a, upto.(x, wa)), vb, va)
          when "wipetr" then a = upto.(y, ha); mask(g.mul(a, over.(x, wb)), vb, va)
          when "wipebl" then a = over.(y, hb); mask(g.mul(a, upto.(x, wa)), vb, va)
          else a = over.(y, hb); mask(g.mul(a, over.(x, wb)), vb, va)
          end
        end

        def move(name)
          y = @rows
          x = @cols
          down = name.end_with?("up", "down")
          n, axis = down ? [h, 2] : [w, 3]
          sign = name.end_with?("left", "up") ? -1.0 : 1.0
          z = p.map { |v| f(f(sign * v) * n).to_i }
          moved = z.map { |q| (0...n).map { |i| q + i } }
          inside = moved.map { |r| r.map { |m| m >= 0 && m < n ? 1 : 0 } }
          # C's %: the sign of the dividend
          zz = moved.map { |r| r.map { |m| (m.remainder(n) + (m < 0 ? n : 0)).clamp(0, n - 1) } }
          inside = along(inside, axis)
          at = along(zz, axis)
          other = down ? x : y
          moved_of = ->(v) { down ? g.at(v, at, other) : g.at(v, other, at) }
          if name.start_with?("slide")
            a = va.map { |v| moved_of.(v) }
            mask(inside, a, vb.map { |v| moved_of.(v) })
          elsif name.start_with?("cover")
            mask(inside, va, vb.map { |v| moved_of.(v) })
          else
            mask(inside, va.map { |v| moved_of.(v) }, vb)
          end
        end

        def smooth(name)
          if name == "radial"
            angle = plane_of { |x, y| Libm.atan2f((x - w / 2).to_f, (y - h / 2).to_f) }
            turn = p.map { |q| f(q - 0.5) * (Math::PI * 2.5) }
            a = g.real_plane(angle, :float64)
            s = (a - scalar(turn, :float64)).to(:float32)
            a_first = false
          else
            pos, fn, a_first = position(name)
            a = g.real_plane(pos)
            s = a - scalar(p.map { |q| fn.(q) }, :float32)
          end
          m = smoothstep(s)
          u, v = a_first ? [va, vb] : [vb, va]
          u.zip(v).map { |i, j| mix(g.real(i), g.real(j), m).byte }
        end

        def slice(name)
          down = name[0] == "v"
          n = down ? h : w
          back = %w[hrslice vdslice].include?(name)
          u = (0...n).map { |v| back ? f(f(f(n - 1.0) - v) / n) : f(v.to_f / n) }
          frac = (0...n).map do |v|
            tenth = back ? f(10.0 * u[v]) : f(f(10.0 * v) / n)
            f(tenth - tenth.floor)
          end
          pick = p.map do |q|
            shift = f(q * 1.5)
            (0...n).map { |i| edge(-0.5, 0, f(u[i] - shift)) > frac[i] ? 1 : 0 } # ss = smooth <= frac ? 0 : 1
          end
          mask(along(pick, down ? 2 : 3), va, vb)
        end

        def wind(name)
          down = name[0] == "v"
          n, across = down ? [h, w] : [w, h]
          v = (0...n).map { |i| f(i.to_f / n) }
          v = v.map { |x| f(1.0 - x) } if %w[hlwind vuwind].include?(name)
          along_ = v.map { |x| f(x * f(1.0 - f(0.2))) }
          r = (0...across).map do |i|
            value = Libm.sinf(down ? f(f(i * f(12.9898)) + 0.0) : f(0.0 + f(i * f(78.233))))
            x = f(value * f(43758.545))
            f(x - x.floor)
          end
          fifth = f(0.2)
          pos = if down
                  along_.map { |a| r.map { |x| f(a + f(fifth * x)) } }
                else
                  r.map { |x| along_.map { |a| f(a + f(fifth * x)) } }
                end
          q = p.map { |x| f(f(1.0 - x) * f(1.0 + fifth)) }
          a = g.real_plane(pos)
          s = (a - scalar(q, :float32)) / f(f(-0.2) - 0.0)
          m = smoothstep(s)
          va.zip(vb).map { |a_, b| mix(g.real(b), g.real(a_), m).byte }
        end

        def steps
          phase = f(0.2)
          s1 = scalar(p.map { |q| edge(f(1.0 - phase), 1, q) })
          s2 = scalar(p.map { |q| edge(phase, 1, q) })
          [s1, s2, scalar(p)]
        end

        def fadecolor(name)
          bg = name == "fadeblack" ? black : white
          s1, s2, m = steps
          flat = ->(v) { scalar([v.to_f] * p.size) }
          va.zip(vb).each_with_index.map do |(a, b), i|
            one = mix(g.real(a), flat.(bg[i]), s1)
            two = mix(flat.(bg[i]), g.real(b), s2)
            mix(one, two, m).byte
          end
        end

        def fadegrays
          grey = lambda do |v|
            if rgb
              total = g.div(g.add(g.add(v[0], v[1]), v[2]), 3)
              next [total, total, total, *v[3..]]
            end
            [v[0], *v[1...3].map { g.flat(h, w, 128) }, *v[3..]]
          end
          ga = grey.(va)
          gb = grey.(vb)
          s1, s2, m = steps
          va.size.times.map do |i|
            one = mix(g.real(va[i]), g.real(ga[i]), s1)
            two = mix(g.real(gb[i]), g.real(vb[i]), s2)
            mix(one, two, m).byte
          end
        end

        def distance
          total = nil
          va.zip(vb).each do |a, b|
            x = g.real(a) / 255.0
            d = x - g.real(b) / 255.0
            total = total.nil? ? d.square : total + d.square
          end
          root = total.sqrt
          near = g.real(g.above(root, scalar(p), g.flat(h, w, 0), g.flat(h, w, 1))) # sqrtf(dist) <= progress
          m = scalar(p)
          va.zip(vb).map { |a, b| mix(mix(g.real(a), g.real(b), near), g.real(b), m).byte }
        end

        def dissolve
          r = plane_of do |x, y|
            v = f(Libm.sinf(f(f(x * f(12.9898)) + f(y * f(78.233)))) * f(43758.545))
            f(f(v - v.floor) * 2.0)
          end
          a = g.real_plane(r)
          s = a + scalar(p.map { |q| f(q * 2.0) }) - 1.5
          below = [f(0.5)].pack("f").unpack1("L") - 1
          va.zip(vb).map { |x, y| g.above(s, [below].pack("L").unpack1("f"), x, y) }
        end

        def pixelize
          dist = p.map { |q| f(f([q, f(1.0 - q)].min * 50.0).ceil / 50.0) }
          sq = dist.map { |d| f(f(f(2.0 * d) * [w, h].min) / 20.0) }
          places = lambda do |n|
            dist.zip(sq).map do |d, s|
              next (0...n).to_a unless d > 0

              (0...n).map { |v| [f(f(f(v / s).floor + 0.5) * s), (n - 1).to_f].min.to_i }
            end
          end
          sx = along(places.(w), 3)
          sy = along(places.(h), 2)
          m = scalar(p)
          va.zip(vb).map do |a, b|
            x = g.real(g.at(a, sy, sx))
            mix(x, g.real(g.at(b, sy, sx)), m).byte
          end
        end

        def circlecrop
          reach = Libm.hypotf((w / 2).to_f, (h / 2).to_f)
          z = p.map { |q| f(Libm.powf(f(2.0 * f(q - 0.5).abs), 3.0) * reach) }
          dist = g.real_plane(plane_of { |x, y| Libm.hypotf((x - w / 2).to_f, (y - h / 2).to_f) })
          half = scalar(p.map { |q| q < 0.5 ? 1 : 0 })
          outside = g.above(dist, scalar(z), g.flat(h, w, 1), g.flat(h, w, 0))
          va.zip(vb).each_with_index.map do |(a, b), i|
            g.where("Greater", outside, 0, black[i], g.where("Greater", half, 0, b, a))
          end
        end

        def rectcrop
          zh = p.map { |q| f(f(q - 0.5).abs * h).to_i }
          zw = p.map { |q| f(f(q - 0.5).abs * w).to_i }
          columns = along(zw.map { |z| (0...w).map { |i| (i - w / 2).abs < z ? 1 : 0 } }, 3)
          lines = along(zh.map { |z| (0...h).map { |i| (i - h / 2).abs < z ? 1 : 0 } }, 2)
          inside = g.mul(lines, columns)
          half = scalar(p.map { |q| q < 0.5 ? 1 : 0 })
          va.zip(vb).each_with_index.map do |(a, b), i|
            g.where("Greater", inside, 0, g.where("Greater", half, 0, b, a), black[i])
          end
        end

        # The mean of the pixels from a place to `size` behind it; the float32 sums of bytes are exact.
        def hblur
          y = @rows
          prog = p.map { |q| q <= 0.5 ? f(q * 2.0) : f(f(1.0 - q) * 2.0) }
          size = prog.map { |q| f(1.0 + f((w / 2).to_f * q)).to_i }
          last = along(size.map { |s| (0...w).map { |i| [i + s, w].min - 1 } }, 3)
          count = g.real(along(size.map { |s| (0...w).map { |i| [s, w - i].min } }, 3))
          before = g.cols((0...w).map { |i| [i - 1, 0].max }, h)
          blurred = lambda do |v|
            sums = g.cumsum(v, 3)
            x = g.at(sums, y, before)
            left = g.mul(x, g.cols((0...w).map { |c| c > 0 ? 1 : 0 }, h))
            total = g.sub(g.at(sums, y, last), left)
            total.lo = [total.lo, 0].max
            g.real(total) / count
          end
          m = scalar(p)
          va.zip(vb).map { |a, b| mix(blurred.(a), blurred.(b), m).byte }
        end

        def zoomin
          zf = p.map { |q| edge(0.5, 1, q) }
          places = lambda do |n|
            zf.map do |z|
              (0...n).map do |i|
                u = f(0.5 + f(f(f(i.to_f / n) - 0.5) * z))
                f(u * f(n - 1.0)).ceil.clamp(0, n - 1)
              end
            end
          end
          sx = along(places.(w), 3)
          sy = along(places.(h), 2)
          m = scalar(p.map { |q| edge(0, 0.5, q) })
          va.zip(vb).map do |a, b|
            x = g.real(g.at(a, sy, sx))
            mix(x, g.real(b), m).byte
          end
        end

        # progress to a power that the difference of the two pixels gives
        def fadepower(name)
          step = f(1.0 / f(255.0))
          power = (0...256).map do |i|
            d = f(i * step)
            f(1.0 + Libm.logf(f(name == "fadefast" ? 1.0 + d : 2.0 - d)))
          end
          weights = p.flat_map { |q| power.map { |e| Libm.powf(q, e) } }
          base = g.mul(Xfade.spread(g, k, [h, w]), 256)
          va.zip(vb).map do |a, b|
            far = g.sub(a, b)
            m = g.real_table(weights, g.add(base, g.clamp(g.max(far, g.mul(far, -1)))))
            x = g.real(a)
            mix(x, g.real(b), m).byte
          end
        end

        def squeeze(name)
          down = name == "squeezeh"
          n = down ? h : w
          inside = []
          at = []
          p.each do |q|
            z = (0...n).map do |v|
              d = f(f(v.to_f / n) - 0.5)
              f(0.5 + f(d / q))
            end
            inside << z.map { |x| x < 0 || x > 1 ? 0 : 1 }
            # at progress 0 the middle is 0 / 0, which is not outside, and lrintf of it is made 0 by (int)
            at << z.map { |x| x.finite? ? f(x * f(n - 1.0)).round(half: :even).clamp(0, n - 1) : 0 }
          end
          inside = along(inside, down ? 2 : 3)
          at = along(at, down ? 2 : 3)
          x = @cols
          y = @rows
          moved = va.map { |a| down ? g.at(a, at, x) : g.at(a, y, at) }
          mask(inside, vb, moved)
        end
      end

      # The planes of the second video where the number is not 0, else those of the first.
      Nodes.written("either") do |g, planes, _a|
        half = (planes.size - 1) / 2
        flag = Xfade.number(g, planes[-1])
        planes[0, half].zip(planes[half...-1]).map { |v, w| g.where("Greater", Xfade.spread(g, flag, v.size), 0, w, v) }
      end

      # progress: that of each frame from `first` to `last`; rgb: whether the planes are G B R (A), else Y U V (A).
      Nodes.written("xfade", %w[transition first last progress rgb]) do |g, planes, a|
        half = (planes.size - 1) / 2
        va = planes[0, half]
        vb = planes[half...-1]
        first = a["first"]
        last = a["last"]
        n = Xfade.number(g, planes[-1])
        size = va[0].size
        k = g.clamp(g.add(n, -first), 0, last - first)
        made = Xfade.new(g, size, a["progress"], k, va, vb, a["rgb"] != 0).make(a["transition"])
        now = Xfade.spread(g, n, size)
        va.zip(vb, made).map { |v, w, m| g.where("Greater", now, last, w, g.where("Greater", now, first - 1, m, v)) }
      end
    end

    module FFmpeg
      module Transitions
        NAMES = %w[fade wipeleft wiperight wipeup wipedown slideleft slideright slideup slidedown circlecrop rectcrop distance
                   fadeblack fadewhite radial smoothleft smoothright smoothup smoothdown circleopen circleclose vertopen vertclose
                   horzopen horzclose dissolve pixelize diagtl diagtr diagbl diagbr hlslice hrslice vuslice vdslice hblur
                   fadegrays wipetl wipetr wipebl wipebr squeezeh squeezev zoomin fadefast fadeslow hlwind hrwind vuwind vdwind
                   coverleft coverright coverup coverdown revealleft revealright revealup revealdown].freeze

        module_function

        # A duration as ffmpeg writes it: seconds, or with s, ms or us; in microseconds.
        def duration(o, key, default)
          m = /\A(-?(?:\d+(?:\.\d*)?|\.\d+))(s|ms|us)?\z/.match(o.fetch(key, default))
          raise Error, "the #{key} #{o[key]}: seconds, or a number with s, ms or us" unless m

          (Rational(m[1].sub(/\.\z/, "").sub(/\A(-?)\./, '\10.')) * { "ms" => 1000, "us" => 1 }.fetch(m[2], 10**6)).to_i
        end

        def xfade(fs, o)
          name = o.fetch("transition", "fade")
          name = NAMES.each_with_index.to_h { |v, i| [i.to_s, v] }.fetch(name, name == "-1" ? "custom" : name)
          raise Error, "the transition #{name}: an expression" if name == "custom" || o.key?("expr")
          raise Error, "the transition #{name}: there is no such one" unless Ops::Xfade::TRANSITIONS.include?(name)
          raise Error, "two inputs" if fs.size != 2

          a, b = fs
          raise Error, "its inputs must be two videos (-i), not one that is split" if a.sources == b.sources

          FFmpeg.alike(fs)
          fs.each(&:flush)
          raise Error, "the times of the frames are not known" unless a.timing

          step, tps = a.timing
          # av_rescale_q: halves away from 0
          offset, length = [["offset", "0"], ["duration", "1"]].map { |k, d| Rational(duration(o, k, d) * tps, 10**6).round }
          raise Error, "a duration of no time" if length <= 0

          first = [0, -(-offset).div(step)].max
          last = (offset + length).div(step) + 1
          raise Error, "a transition of more than 4096 frames" if last - first >= 4096

          progress = (first..last).map do |n|
            Vision.f32(1.0 - Vision.f32(Vision.f32(n * step - offset) / Vision.f32(length))).clamp(0.0, 1.0)
          end
          if Ops::Xfade.reads_outside(name, progress, [a.h, a.w])
            raise Error, "#{name}: its first frame, at progress 1, reads memory beside the frame (the offset is a whole number of frames)"
          end

          a.syncs << ["xfade", first, last]
          out = a.fork
          outs = out.names.map { out.name! }
          out.node!("xfade", [*a.names, *b.names, "n"], outs, transition: name, first: first, last: last, progress: progress,
                                                              rgb: a.comps.include?("r") ? 1 : 0)
          out.names = outs
          out
        end
      end

      filter("xfade", %w[yuv444p yuva444p gbrp gbrap gray], %w[transition duration offset expr]) { |fs, o| Transitions.xfade(fs, o) }
    end
  end
end
