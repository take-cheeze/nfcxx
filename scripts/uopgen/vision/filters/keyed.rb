# frozen_string_literal: true
# scripts/vision_ffmpeg_key.py but what keys.rb has, in Ruby: the options of the operators of keyed_ops.rb. The registrations of
# the shared tables over three colours (cube files) are also used by haldclut.
require_relative "keyed_ops"

module UopGen
  module Vision
    module FFmpeg
      module Keyed
        module_function

        def f32(x) = Vision.f32(x)

        def floats(o, keys, default, lo, hi) = Keys.floats(o, keys, default, lo, hi)

        def rgb(f) = Keys.rgb_planes(f)

        # --- scalers for pictures of few colours

        def scaler(f, o, name, most)
          n = FFmpeg.int_option(o, "n", 3, 2, most)
          # as these filters read a pixel: the order in which hqx and xbr name the colours is that of a little-endian word
          order = { "hqx" => "rgba", "xbr" => "bgrx" }.fetch(name, f.comps)
          planes = order.chars.map { |c| f.comps.index(c) }
          f.on(planes, name, n: n)
          f.w, f.h = n * f.w, n * f.h
          nil
        end

        # --- colours

        def monochrome(f, o)
          cb, cr, size, high = floats(o, %w[cb cr], 0, -1, 1) + floats(o, ["size"], 1, 0.1, 10) + floats(o, ["high"], 0, 0, 1)
          i = f32(1.0 / 255.0)
          b = f32(cb * 0.5)
          r = f32(cr * 0.5)
          size = f32(1.0 / size)
          u = Array.new(65_536) { |k| f32(f32((k >> 8) * i) - 0.5) }
          v = Array.new(65_536) { |k| f32(f32((k & 255) * i) - 0.5) }
          near = Array.new(65_536) do |k|
            x = f32(b - u[k])
            z = f32(r - v[k])
            d = f32(f32(f32(x * x) + f32(z * z)) * size)
            expf(-d.clamp(0.0, 1.0))
          end
          y = Array.new(256) { |k| f32(k * i) }
          beta = f32(0.6)
          t = y.map do |x|
            low = f32(f32(x / beta) - 1.0).abs
            up = f32(f32(1.0 - x) / f32(1.0 - beta))
            got = x < beta ? f32(1.0 - f32(low * low)) : f32(f32(up * up) * f32(3.0 - f32(2.0 * up)))
            f32(got + f32(f32(1.0 - got) * f32(1.0 - high)))
          end
          rest = y.zip(t).map { |x, k| f32(f32(1.0 - k) * x) }
          f.on([0, 1, 2], "monochrome", near: near, level: y, mix: t, rest: rest, shrink: f.sub[1].dup)
          nil
        end

        def expf(x)
          @expf ||= Fiddle::Function.new(Fiddle.dlopen("libm.so.6")["expf"], [Fiddle::TYPE_FLOAT], Fiddle::TYPE_FLOAT)
          @expf.call(x)
        end

        def chromanr(f, o)
          near = FFmpeg.float_option(o, "thres", 30, 1, 200).to_i
          each = %w[threy threu threv].map { |k| FFmpeg.float_option(o, k, 200, 1, 200).to_i }
          size, step = [["size", 5, 100], ["step", 1, 50]].map do |k, d, most|
            %w[w h].map { |c| FFmpeg.int_option(o, k + c, d, 1, most) }
          end
          if (2 * size[0] / step[0] + 1) * (2 * size[1] / step[1] + 1) > 1000
            raise Error, "chromanr: a window of #{2 * size[0] + 1}x#{2 * size[1] + 1} with steps of #{step[0]} and #{step[1]}"
          end
          raise Error, "chromanr: threy, threu or threv below thres" if each.min < [near, 200].min

          far = FFmpeg.choice(o, "distance", "manhattan", { "manhattan" => 0, "euclidean" => 1, "0" => 0, "1" => 1 })
          f.on([0, 1, 2], "chromanr", threshold: far != 0 ? near**2 : near, euclidean: far, size: size, step: step, shrink: f.sub[1].dup)
          nil
        end

        def yaepblur(f, o)
          r = FFmpeg.int_option(o, "radius", 3, 0, 2**31 - 1)
          planes = FFmpeg.int_option(o, "planes", 1, 0, 15)
          sigma = FFmpeg.int_option(o, "sigma", 128, 1, 2**31 - 1)
          r = [r, ([f.w, f.h].min + 1) / 2].min
          raise Error, "yaepblur: a radius of #{r} and a sigma of #{sigma}" if r > 80 || sigma > 2**22 # sums of squares in 32 bits

          f.sub.size.times { |p| f.on([p], "yaepblur", radius: r, sigma: sigma) if (planes >> p) & 1 == 1 && r != 0 }
          nil
        end

        # --- tables over three colours

        INTERP3 = %w[nearest trilinear tetrahedral pyramid prism].freeze
        INTERP1 = %w[nearest linear cubic cosine spline].freeze

        def interp3(o)
          names = INTERP3.to_h { |n| [n, n] }.merge(INTERP3.each_with_index.to_h { |n, i| [i.to_s, n] })
          FFmpeg.choice(o, "interp", "tetrahedral", names)
        end

        # A .cube file with LUT_1D_SIZE or LUT_3D_SIZE -> [its rows of three numbers, the scales of what is looked up]
        def read_rows(path, kind, least, most)
          ends = kind == "1D" ? [".cube", ".1dlut"] : [".cube"]
          raise Error, "the file #{path}: only .cube" unless path.downcase.end_with?(*ends)

          begin
            lines = File.readlines(path, chomp: true, encoding: "UTF-8").map(&:strip)
          rescue SystemCallError => e
            raise Error, e.message
          end
          number = lambda do |t|
            f32(Float(t.sub(/\.(?=\z|[eE])/, ".0")))
          rescue ArgumentError
            raise Error, "the file #{path}: the number #{t}"
          end
          lo = [0.0] * 3
          hi = [1.0] * 3
          size = 0
          rows = []
          lines.each do |s|
            words = s.split
            if size == 0
              size = !words.empty? && words[0] == "LUT_#{kind}_SIZE" ? Integer(words[1], 10) : 0
            elsif rows.size == size**(kind == "3D" ? 3 : 1)
              break
            elsif s.start_with?("DOMAIN_MIN ")
              lo = words[1, 3].map(&number)
            elsif s.start_with?("DOMAIN_MAX ")
              hi = words[1, 3].map(&number)
            elsif s.start_with?("LUT_1D_INPUT_RANGE ") && kind == "1D"
              lo, hi = words[1, 2].map { |v| [number.(v)] * 3 }
            elsif !words.empty? && !"#T".include?(words[0][0])
              rows << words[0, 3].map(&number)
            end
          end
          unless size >= least && size <= most && rows.size == size**(kind == "3D" ? 3 : 1) &&
                 rows.all? { |r| r.size == 3 && r.all?(&:finite?) } && (lo + hi).all?(&:finite?)
            raise Error, "the file #{path}: no table LUT_#{kind}_SIZE from #{least} to #{most}"
          end

          [rows, lo.zip(hi).map { |a, b| b != a ? f32((1.0 / f32(b - a)).clamp(0, 1)) : 1.0 }]
        end

        # Between which of n points in each direction the 256 values are, for points that are numbered with the steps `by`.
        def between(n, scale, how, by)
          top = f32(n - 1)
          v = Array.new(256) { |i| f32(i * f32(1.0 / 255.0)) }
          x = scale.map { |s| k = f32(s * top); v.map { |i| f32(i * k).clamp(0.0, top) } }
          at = x.map { |row| row.map { |i| (i + (how == "nearest" ? 0.5 : 0)).to_i } }
          { interp: how,
            at: at.zip(by).flat_map { |row, k| row.map { |i| i * k } },
            part: x.zip(at).flat_map { |row, a| row.zip(a).map { |i, j| f32(i - f32(j)) } },
            step: at.zip(by).flat_map { |row, k| row.map { |i| ([i + 1, n - 1].min - i) * k } } }
        end

        def lut3d(f, o)
          how = interp3(o)
          if o.key?("file")
            points, scale = read_rows(o["file"], "3D", 2, 65)
            n = Math.cbrt(points.size).round
            points = (0...n).flat_map { |i| (0...n).flat_map { |j| (0...n).map { |k| points[(k * n + j) * n + i] } } }
          else
            n = 32
            scale = [1.0] * 3
            step = f32(1.0 / (n - 1))
            c = Array.new(n) { |i| f32(i * step) }
            points = c.flat_map { |r| c.flat_map { |g| c.map { |b| [r, g, b] } } }
          end
          f.on(rgb(f), "lut3d", points: points.transpose.flatten(1), **between(n, scale, how, [n * n, n, 1]))
          nil
        end

        # --- edges, and parts of the frame

        EDGES = %w[wires colormix canny].freeze

        def edgedetect(f, o)
          high, low = [["high", 50.0 / 255], ["low", 20.0 / 255]].map { |k, d| (FFmpeg.float_option(o, k, d, 0, 1) * 255.0 + 0.5).to_i }
          names = EDGES.to_h { |n| [n, n] }.merge(EDGES.each_with_index.to_h { |n, i| [i.to_s, n] })
          mode = FFmpeg.choice(o, "mode", "wires", names)
          raise Error, "edgedetect: low is above high" if low > high

          fmts = { "wires" => ["gray"], "colormix" => %w[gray gbrp], "canny" => %w[gray gbrp yuv420p yuv422p yuv444p] }[mode]
          raise Error, "edgedetect=mode=#{mode} would convert #{f.fmt}" unless fmts.include?(f.fmt)

          asked = o.fetch("planes", "y+u+v").split("+", -1)
          raise Error, "edgedetect: planes=#{o['planes']}" if asked.any? { |n| n.size != 1 || !"yuvrgb".include?(n) }

          bits = { "y" => 0, "u" => 1, "v" => 2, "g" => 0, "b" => 1, "r" => 2 }
          asked.map { |n| bits[n] }.select { |p| p < f.sub.size }.uniq.sort.each do |p|
            f.on([p], "edgedetect", low: low, high: high, mix: mode == "colormix" ? 1 : 0)
          end
          nil
        end

        def delogo(f, o)
          x, y, w, h = %w[x y w h].map { |k| FFmpeg.whole(FFmpeg.evaluate("delogo", o.fetch(k, "-1"), {}, %w[x y w h n t]), k) }
          if [x, y].min < 1 || [w, h].min < 1 || x + w >= f.w || y + h >= f.h
            raise Error, "delogo: #{w}x#{h} at #{x},#{y} in #{f.w}x#{f.h}, which needs a pixel around it"
          end
          raise Error, "delogo: after a filter for the shape of the pixels" unless f.square

          x -= 1
          y -= 1
          w += 2
          h += 2
          show = Text.switch(o.fetch("show", "0")) ? 1 : 0
          f.sub.each_with_index do |(sx, sy), p|
            ph, pw = f.size(p)
            px = x >> sx
            py = y >> sy
            lw = -(-(w + x % (1 << sx)) >> sx)
            lh = -(-(h + y % (1 << sy)) >> sy)
            f.on([p], "delogo", box: [px, py, [px + lw, pw].min - 1, [py + lh, ph].min - 1], show: show)
          end
          nil
        end

        # --- what looks at the whole frame

        def maskfun(f, o)
          low, high, fill, total = [["low", 10], ["high", 10], ["fill", 0], ["sum", 10]].map { |k, d| FFmpeg.int_option(o, k, d, 0, 65_535) }
          named = FFmpeg.planes(o, f)
          chosen = (0...f.sub.size).map { |p| named.include?(p) ? 1 : 0 }
          area = ->(p) { f.size(p).reduce(:*) }
          pixels = (0...f.sub.size).select { |p| chosen[p] == 1 }.sum(&area)
          if 255 * (0...f.sub.size).sum(&area) >= 2**30
            raise Error, "maskfun: the sum of a #{f.w}x#{f.h} frame needs more than 32 bits"
          end

          limit = total * pixels
          f.on((0...f.sub.size).to_a, "maskfun", low: low, high: high, fill: [fill, 255].min,
                                                 limit: pixels != 0 && limit <= 255 * pixels ? limit : -1, chosen: chosen)
          nil
        end

        MORPHS = %w[erode dilate open close gradient tophat blackhat].freeze

        # The second input is the element, of every frame anew.
        def morpho(fs, o)
          FFmpeg.alike(fs, size: false)
          f, element = fs
          names = MORPHS.to_h { |m| [m, m] }.merge(MORPHS.each_with_index.to_h { |m, i| [i.to_s, m] })
          mode = FFmpeg.choice(o, "mode", "erode", names)
          raise Error, "morpho: the element of the first frame only" unless %w[all 1].include?(o.fetch("structure", "all"))

          FFmpeg.planes({ "planes" => o.fetch("planes", "7") }, f).each do |p|
            h, w = element.size(p)
            raise Error, "morpho: an element of #{w}x#{h}" if h * w > 121

            f.on([p], "morpho", others: [element], mode: mode)
          end
          f
        end

        def normalize(f, o)
          raise Error, "normalize: smoothing is over the frames before" if FFmpeg.int_option(o, "smoothing", 0, 0, 2**28) != 0

          black, white = [["blackpt", "black"], ["whitept", "white"]].map { |k, d| Text.colour(o.fetch(k, d))[0, 3] }
          mix = %w[independence strength].map { |k| FFmpeg.float_option(o, k, 1, 0, 1) }
          f.on(rgb(f), "normalize", black: black.map { |v| v + (v & 1) }, white: white.map { |v| v + (v & 1) }, mix: mix)
          nil
        end

        # --- stereoscopic pictures: the arithmetic of config_output and filter_frame in vf_stereo3d.c

        GREY = [19_595, 38_470, 7471].freeze
        NONE = [0, 0, 0].freeze

        # The rows for R, G and B: [what of the left picture, what of the right one].
        def self.of(*rows)
          ones = { "r" => [65_536, 0, 0], "g" => [0, 65_536, 0], "b" => [0, 0, 65_536], "y" => GREY, " " => NONE }
          rows.flat_map { |row| k, side = row.chars; %w[l r].map { |s| side == s ? ones[k] : NONE } }
        end

        ANAGLYPH = {
          "arbg" => of("yl", " l", "yr"), "argg" => of("yl", "yr", " l"), "arcg" => of("yl", "yr", "yr"), "arch" => of("yl", "gr", "br"),
          "arcc" => of("rl", "gr", "br"), "agmg" => of("yr", "yl", "yr"), "agmh" => of("rr", "yl", "br"), "agmc" => of("rr", "gl", "br"),
          "aybg" => of("yr", "yr", "yl"), "aybh" => of("rr", "gr", "yl"), "aybc" => of("rr", "gr", "bl"),
          "arcd" => [[29_884, 32_768, 11_534], [-2818, -5767, -131], [-2621, -2490, -1049], [24_773, 48_103, -1180], [-983, -1376, -328],
                     [-4719, -7406, 80_347]],
          "agmd" => [[-4063, -10_354, -2556], [34_669, 46_203, 1573], [18_612, 43_778, 9372], [-1049, -983, -4260], [-983, -1769, 1376],
                     [590, 4915, 61_407]],
          "aybd" => [[69_599, -13_435, 19_595], [-1048, -8061, -1114], [-1704, 59_507, 4456], [393, 4063, -1114], [-2490, -11_338, 1442],
                     [6160, 12_124, 59_703]]
        }.freeze
        LAYOUTS = %w[sbsl sbsr abl abr irl irr icl icr].to_h { |k| [k, k] }
                  .merge("sbs2l" => "sbs2l", "sbs2r" => "sbs2r", "ab2l" => "ab2l", "ab2r" => "ab2r", "tbl" => "abl", "tbr" => "abr",
                         "tb2l" => "ab2l", "tb2r" => "ab2r").freeze

        def stereo3d(f, o)
          have = FFmpeg.choice(o, "in", "sbsl", LAYOUTS)
          want = FFmpeg.choice(o, "out", "arcd", LAYOUTS.merge(["ml", "mr", "chl", "chr", *ANAGLYPH.keys].to_h { |k| [k, k] }))
          kind = have[0, 2]
          if ANAGLYPH.key?(want) && !%w[rgb24 bgr24].include?(f.fmt)
            raise Error, "stereo3d would convert #{f.fmt}"
          end
          raise Error, "stereo3d=#{have}:#{want} reads rows below the frame" if kind == "ir" && want[0, 2] == "ch"

          tall = %w[ab ir].include?(kind)
          w = f.w / (tall ? 1 : 2)
          h = f.h / (tall ? 2 : 1)
          odd = (f.w.odd? && w != f.w) || (f.h.odd? && h != f.h)
          return if have == want && !odd
          if odd || w % (1 << f.sub.map { |s| s[0] }.max) != 0 || h % (1 << f.sub.map { |s| s[1] }.max) != 0
            raise Error, "stereo3d=#{have}:#{want} of #{f.w}x#{f.h}"
          end

          second = have[-1] == "r" # whether the left eye's picture is the second one; and whether it is to be
          other = want[-1] == "r"
          first = second != other
          if ANAGLYPH.key?(want)
            first = second
          elsif %w[ml mr].include?(want) && kind == "ir"
            first = other
          elsif kind == "ic" && !%w[ch ml mr].include?(want[0, 2])
            first = want[0, 2] == "ic" ? second : other
          end
          first = first ? 1 : 0
          axis = tall ? 2 : 3

          # the name of the plane p of the first or of the second picture
          view = lambda do |k, p|
            n = (axis == 2 ? h : w) >> f.sub[p][3 - axis]
            g = f.fork
            where = (0...n).map { |i| %w[ir ic].include?(kind) ? i * 2 + k : i + k * n }
            g.on([p], "pick", rows: axis == 2 ? where : [-1], cols: axis == 3 ? where : [-1])
            g.names[p]
          end
          which = %w[ml mr].include?(want) ? [first] : [first, 1 - first]
          two = (0...f.sub.size).map { |p| which.map { |k| view.(k, p) } }
          if ANAGLYPH.key?(want)
            out = Array.new(3) { f.name! }
            f.node!("anaglyph", [0, 1].flat_map { |k| (0...3).map { |p| two[p][k] } }, out, matrix: ANAGLYPH[want].flatten)
            f.names = f.comps.chars.map { |c| out["rgb".index(c)] }
          else
            name, more = { "m" => ["", {}], "sb" => ["hstack", {}], "ab" => ["vstack", {}], "ir" => ["interleave", { axis: 2, mean: 0 }],
                           "ic" => ["interleave", { axis: 3, mean: 0 }], "ch" => ["checkerboard", {}] }[%w[ml mr].include?(want) ? "m" : want[0, 2]]
            f.names = two.map { |names| names[0] }
            two.each_with_index do |names, p|
              next if name.empty?

              f.names[p] = f.name!
              f.node!(name, names, [f.names[p]], **more)
            end
            w *= 2 if %w[sb ic ch].include?(want[0, 2])
            h *= 2 if %w[ab ir].include?(want[0, 2])
          end
          f.w = w
          f.h = h
          nil
        end
      end

      { "epx" => [RGBA4, 4], "hqx" => [["bgra"], 4], "xbr" => [["bgr0"], 4] }.each do |name, (fmts, most)|
        filter(name, fmts, ["n"], &one { |f, o| Keyed.scaler(f, o, name, most) })
      end
      filter("monochrome", [*P4, *YUVA], %w[cb cr size high], &one { |f, o| Keyed.monochrome(f, o) })
      filter("chromanr", [*P4, *YUVA], %w[thres sizew sizeh stepw steph threy threu threv distance], &one { |f, o| Keyed.chromanr(f, o) })
      filter("yaepblur", [*P4, *YUVA], %w[radius/r planes/p sigma/s], &one { |f, o| Keyed.yaepblur(f, o) })
      filter("edgedetect", PLANAR, %w[high low mode planes], &one { |f, o| Keyed.edgedetect(f, o) })
      filter("maskfun", [*P4, "gray", "yuva420p", "yuva444p", "gbrp", "gbrap"], %w[low high planes fill sum], &one { |f, o| Keyed.maskfun(f, o) })
      filter("normalize", [*RGBS, *RGBA4, "gbrap"], %w[blackpt whitept smoothing independence strength], &one { |f, o| Keyed.normalize(f, o) })
      filter("morpho", [*P4, "gray", "gbrp", "yuva420p", "yuva444p", "gbrap"], %w[mode planes structure]) { |fs, o| Keyed.morpho(fs, o) }
      filter("delogo", [*P4, "gray", "yuva420p"], %w[x y w h show], &one { |f, o| Keyed.delogo(f, o) })
      filter("stereo3d", [*P4, *RGBS, *RGBA4, *YUVA], %w[in out], &one { |f, o| Keyed.stereo3d(f, o) })
      filter("lut3d", [*RGBS, *RGBA4, "gbrap"], %w[file clut interp], &one { |f, o| Keyed.lut3d(f, o) })
    end
  end
end
