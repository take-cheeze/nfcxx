# frozen_string_literal: true
# The filters that were left of the Python front end, in Ruby: lut1d, mergeplanes, pseudocolor, super2xsai, haldclut,
# smartblur and sab (scripts/vision_ffmpeg_filters.py, vision_ffmpeg_warp.py, vision_ffmpeg_denoise.py and the operators of
# vision_filters_time.py, vision_filters_warp.py and vision_filters_denoise.py).
require_relative "keyed"
require_relative "content"
require_relative "swscale"

module UopGen
  module Vision
    module Ops
      module Last
        module_function

        # Three planes, whose pixels are compared as one colour: 2xSaI's choices, made as arithmetic.
        def super2xsai(g, planes, _a)
          h, w = planes[0].size
          clip = ->(at, n) { at.map { |i| i.clamp(0, n - 1) } }
          rows = [-1, 0, 1, 2].map { |d| clip.((0...h).map { |i| i + d }, h) }
          cols = [-1, 0, 1, 2].map { |d| clip.((0...w).map { |i| i + d }, w) }
          parts = planes.map { |v| rows.map { |r| cols.map { |c| g.pick(g.pick(v, 2, r), 3, c) } } }
          # with the pixels past the edges, so that two pixels at the same distance are one comparison wherever they are
          wide = planes.map { |v| g.pick(g.pick(v, 2, clip.((-1...(h + 2)).to_a, h)), 3, clip.((-1...(w + 2)).to_a, w)) }
          compared = {}
          every = ->(*bits) { bits.drop(1).reduce(bits[0]) { |s, b| g.min(s, b) } }
          same = lambda do |p, q|
            (r, c), (y, x) = [p.divmod(10), q.divmod(10)].sort
            down = y - r
            right = x - c
            left = [0, -right].max
            compared[[down, right]] ||= begin
              n = h + 3 - down
              m = w + 3 - right.abs
              ends = [[0, left], [down, left + right]].map do |i, j|
                wide.map { |v| g.pick(g.pick(v, 2, (0...n).map { |k| k + i }), 3, (0...m).map { |k| k + j }) }
              end
              every.(*ends[0].zip(ends[1]).map { |a, b| g.where("Equal", a, b, 1, 0) })
            end
            g.pick(g.pick(compared[[down, right]], 2, (0...h).map { |k| k + r }), 3, (0...w).map { |k| k + c - left })
          end
          no = ->(b) { g.sub(g.flat(h, w, 1), b) }
          pixel = ->(v, p) { v[p / 10][p % 10] }
          mean = lambda do |*ps|
            parts.map { |v| g.shr(g.sum(ps.map { |p| [pixel.(v, p), 1] }), ps.size == 2 ? 1 : 2) }
          end
          pick_if = ->(bit, yes, other) { yes.zip(other).map { |y, n| g.where("Equal", bit, 1, y, n) } }
          one = ->(p) { parts.map { |v| pixel.(v, p) } }
          up = same.(21, 12) # the two diagonals
          down = same.(11, 22)
          votes = nil
          [[10, 31], [20, 1], [32, 23], [2, 13]].each do |p, q|
            a = no.(every.(same.(12, p), same.(12, q)))
            b = no.(every.(same.(11, p), same.(11, q)))
            r = g.sub(a, b)
            votes = votes.nil? ? r : g.add(votes, r)
          end
          triples = one.(11).zip(one.(12), mean.(11, 12))
          both = triples.map do |x, y, m|
            g.where("Greater", votes, 0, y, g.where("Greater", g.mul(votes, -1), 0, x, m))
          end
          e = same
          cond = every.(e.(12, 22), e.(22, 31), no.(e.(21, 32)), no.(e.(22, 30)))
          yes = mean.(22, 22, 22, 21)
          inner_cond = every.(e.(11, 21), e.(21, 32), no.(e.(31, 22)), no.(e.(21, 33)))
          inner = pick_if.(inner_cond, mean.(21, 21, 21, 22), mean.(21, 22))
          low = pick_if.(cond, yes, inner)
          cond = every.(e.(12, 22), e.(12, 1), no.(e.(11, 2)), no.(e.(12, 0)))
          yes = mean.(12, 12, 12, 11)
          inner_cond = every.(e.(11, 21), e.(11, 2), no.(e.(1, 12)), no.(e.(11, 3)))
          inner = pick_if.(inner_cond, mean.(12, 11, 11, 11), mean.(11, 12))
          high = pick_if.(cond, yes, inner)
          right = [high, low].map do |flat|
            r = pick_if.(every.(up, down), both, flat)
            c1 = every.(up, no.(down))
            yes1 = one.(21)
            c2 = every.(down, no.(up))
            inner = pick_if.(c2, one.(11), r)
            pick_if.(c1, yes1, inner)
          end
          m = mean.(21, 11)
          first = every.(down, no.(up), e.(10, 11), no.(e.(11, 32)))
          second = every.(e.(11, 20), e.(12, 11), no.(e.(10, 21)), no.(e.(11, 30)))
          left_low = pick_if.(g.max(first, second), m, one.(21))
          first = every.(up, no.(down), e.(20, 21), no.(e.(21, 2)))
          second = every.(e.(10, 21), e.(22, 21), no.(e.(20, 11)), no.(e.(21, 0)))
          left_high = pick_if.(g.max(first, second), m, one.(11))
          n = (0...(2 * w)).map { |i| i / 2 + i % 2 * w }
          k = (0...(2 * h)).map { |i| i / 2 + i % 2 * h }
          (0...3).map do |i|
            top, bottom = [[left_high, right[0]], [left_low, right[1]]].map { |q, r| g.pick(g.beside(q[i], r[i]), 3, n) }
            g.pick(g.stack(top, bottom), 2, k)
          end
        end

        # R, G, B, and then the same of the image that is the table.
        def haldclut(g, planes, a)
          n = a["points"]
          size = n**3
          side = Math.sqrt(size).round
          table = planes[3..].map { |v| g.pick(g.pick(v, 2, 0...side), 3, 0...side) }
          point = lambda do |i|
            i = g.clamp(i, 0, size - 1)
            table.map { |v| g.real(g.taken(v, i)) / 255 }
          end
          Keyed.lut3d(g, planes[0, 3], a, point)
        end

        # sws_getGaussianVec: a normalized Gauss curve of standard deviation radius.
        def gaussian(radius, quality)
          n = (radius * quality + 0.5).to_i | 1
          middle = (n - 1) * 0.5
          c = Array.new(n) { |i| Math.exp(-(i - middle) * (i - middle) / (2 * radius * radius)) / Math.sqrt(2 * radius * Math::PI) }
          total = c.reduce(0.0) { |s, v| s + v }
          c.map { |v| v * (1.0 / total) }
        end

        def room(v, n, name)
          raise Error, "#{name}: a plane of #{v.w}x#{v.h} for a filter of #{n} weights" if v.size.min < n
        end

        def smartblur(g, planes, a)
          v = planes[0]
          strength = Vision.f32(a["strength"])
          t = a["threshold"]
          vec = gaussian(Vision.f32(a["radius"]), 3.0).map { |c| c * strength }
          vec[vec.size / 2] += 1.0 - strength
          room(v, vec.size, "smartblur")
          out = Swscale.blurred(g, v, vec)
          return [out] if t == 0

          diff = g.sub(v, out)
          if t > 0
            inner = g.where("Greater", diff, t, g.add(v, -t), out)
            up = g.where("Greater", diff, 2 * t, v, inner)
            inner = g.where("Greater", diff, -t - 1, out, g.add(v, t))
            down = g.where("Greater", diff, -2 * t - 1, inner, v)
          else # t < 0: the first test of each branch is what decides most
            inner = g.where("Greater", diff, -2 * t, out, g.add(out, -t))
            up = g.where("Greater", diff, -t, inner, v)
            inner = g.where("Greater", diff, 2 * t - 1, g.add(out, t), out)
            down = g.where("Greater", diff, t - 1, v, inner)
          end
          [g.clamp(g.where("Greater", diff, 0, up, down))]
        end

        # vf_sab.c: the mean of a square around each pixel, weighted by the distance and by how alike a blurred picture is there.
        def sab(g, planes, a)
          v = planes[0]
          radius, pre, strength = %w[radius pre strength].map { |k| Vision.f32(a[k]) }
          n = (radius * 3.0 + 0.5).to_i | 1
          ahead = gaussian(pre, 3.0)
          room(v, [n, ahead.size].max, "sab")
          blur = Swscale.blurred(g, v, ahead)
          colour = gaussian(strength, 5.0)
          table = (0...512).map do |i|
            k = i - 256 + colour.size / 2
            d = k >= 0 && k < colour.size ? colour[k] : 0.0
            (d / colour[colour.size / 2] * (1 << 12) + 0.5).to_i
          end
          near = gaussian(radius, 3.0)
          around = lambda do |size, o|
            (0...size).map do |i|
              at = (i + o - n / 2).abs
              at > size - 1 ? 2 * (size - 1) - at : at
            end
          end
          rows = (0...n).map { |j| [g.pick(v, 2, around.(v.h, j)), g.pick(blur, 2, around.(v.h, j))] }
          total = nil
          div = nil
          n.times do |j|
            n.times do |i|
              weight = (near[i] * near[j] * (1 << 10) + 0.5).to_i
              next if weight == 0

              q, alike = rows[j].map { |p| g.pick(p, 3, around.(v.w, i)) }
              factor = g.mul(g.table(table, g.add(g.sub(blur, alike), 256)), weight)
              term = g.mul(q, factor)
              total = total.nil? ? term : g.add(total, term)
              div = div.nil? ? factor : g.add(div, factor)
            end
          end
          div = g.clamp(div, 1, div.hi)
          [g.over(g.add(total, g.shr(div, 1)), div, 255)]
        end
      end

      { "super2xsai" => [], "haldclut" => %w[interp at part step points], "smartblur" => %w[radius strength threshold],
        "sab" => %w[radius pre strength] }.each do |name, attrs|
        Nodes.written(name, attrs) { |g, planes, a| Last.public_send(name, g, planes, a) }
      end
    end

    module FFmpeg
      module Last
        module_function

        def f32(x) = Vision.f32(x)

        # For each plane of the result: [the input, its plane].
        def mapping(o)
          out = if o.key?("mapping")
                  text = o["mapping"]
                  m = 99
                  if /\A(0x[0-3]+|\d+)\z/.match?(text)
                    raise Error, "the mapping #{text}" if /\A0\d*[1-9]/.match?(text)

                    m = Integer(text)
                  end
                  n = %w[gray gray8].include?(o["format"]) ? 1 : 3
                  (0...n).map { |i| [(m >> (8 * (n - 1 - i) + 4)) & 15, (m >> (8 * (n - 1 - i))) & 15] }
                else
                  (0...3).map { |i| [FFmpeg.int_option(o, "map#{i}s", 0, 0, 3), FFmpeg.int_option(o, "map#{i}p", 0, 0, 3)] }
                end
          raise Error, "the mapping #{o['mapping']}" if out.any? { |a, b| a > 3 || b > 3 }

          out
        end

        def mergeplanes(fs, o)
          fmt = o.fetch("format", "yuva444p")
          raise Error, "the format #{fmt}" unless [*P4, "gbrp"].include?(fmt)
          raise Error, "packed frames" if fs.any? { |f| %w[rgb24 bgr24].include?(f.fmt) }

          m = mapping(o)
          out = fs[0].fork
          out.be(fmt, fs[0].w, fs[0].h)
          fs.each(&:flush)
          names = m.each_with_index.map do |(s, k), p|
            if fs[s].nil? || k >= fs[s].sub.size || fs[s].size(k) != out.size(p)
              raise Error, "the plane #{k} of the input #{s} as the plane #{p} of #{fmt}"
            end

            fs[s].names[k]
          end
          out.names = names
          out
        end

        def pseudocolor(f, o)
          return if FFmpeg.choice(o, "preset", "none", { "none" => -1, "-1" => -1 }) != -1

          index = FFmpeg.int_option(o, "index", 0, 0, 3)
          opacity = f32(FFmpeg.float_option(o, "opacity", 1, 0, 1))
          raise Error, "the plane #{index} of #{f.fmt}" if index >= f.sub.size

          base = f.fork
          env = { "w" => f.w.to_f, "h" => f.h.to_f, "ymin" => 16.0, "umin" => 16.0, "vmin" => 16.0, "ymax" => 235.0,
                  "umax" => 240.0, "vmax" => 240.0, "amin" => 0.0, "amax" => 255.0 }
          names = base.names
          f.sub.each_with_index do |(sw, sh), p|
            e = Text::Expression.new(o.fetch("c#{p}", "val"), ["val", *env.keys])
            t = (0...256).map { |v| FFmpeg.whole(f32(e.call(env.merge("val" => v.to_f))), "c#{p} of #{v}") }
            got = Array.new(65_536) do |k|
              src = k & 255
              v = t[k >> 8]
              v >= 0 && v <= 255 ? f32(src + f32(f32(v - src) * opacity)).truncate : src
            end
            raise Error, "what leaves 0..255" if got.min < 0 || got.max > 255

            h, w = f.size(p)
            g = base.fork
            if base.size(index) != [h, w]
              iw, ih = f.sub[index]
              rows = (0...h).map { |n| (n << sh) >> ih }
              cols = (0...w).map { |n| (n << sw) >> iw }
              raise Error, "an odd size" if rows[-1] >= base.size(index)[0] || cols[-1] >= base.size(index)[1]

              Places.pick([g], index, rows: rows, cols: cols)
            end
            g.names = names.each_with_index.map { |n, k| k == p ? g.names[index] : n }
            if opacity == 1 && t.all? { |v| v >= 0 && v <= 255 }
              f.flush
              f.names[p] = g.names[p]
              FFmpeg.table_on(t, f, p)
            else
              f.on([p], "lut2", others: [g], table: got)
            end
          end
          nil
        end

        def super2xsai(f, _o)
          f.on([0, 1, 2], "super2xsai")
          f.w, f.h = 2 * f.w, 2 * f.h
          nil
        end

        def lut1d(f, o)
          names = Keyed::INTERP1.each_with_index.to_h { |n, i| [i.to_s, n] }.merge(Keyed::INTERP1.to_h { |n| [n, n] })
          how = FFmpeg.choice(o, "interp", "linear", names)
          if o.key?("file")
            rows, scale = Keyed.read_rows(o["file"], "1D", 2, 65_536)
            lut = rows.transpose
          else
            lut = [Array.new(32) { |i| f32(i * f32(1.0 / 31)) }] * 3
            scale = [1.0] * 3
          end
          n = lut[0].size
          Keyed.rgb(f).zip(lut, scale) do |p, t, k|
            step = f32(f32(k / 255.0) * f32(n - 1))
            values = (0...256).map do |x|
              s = f32(x * step)
              prev = s.to_i
              after = [prev + 1, n - 1].min
              d = f32(s - f32(prev))
              y0 = t[[prev - 1, 0].max]
              y1 = t[prev]
              y2 = t[after]
              y3 = t[[after + 1, n - 1].min]
              v = case how
                  when "nearest" then t[f32(s + 0.5).to_i]
                  when "linear", "cosine"
                    m = how == "linear" ? d : f32(f32(1.0 - Ops::Libm.cosf(f32(d * Math::PI))) * 0.5)
                    f32(y1 + f32(f32(y2 - y1) * m))
                  when "cubic"
                    a0 = f32(f32(f32(y3 - y2) - y0) + y1)
                    dd = f32(d * d)
                    u = f32(f32(a0 * d) * dd)
                    u = f32(u + f32(f32(f32(y0 - y1) - a0) * dd))
                    u = f32(u + f32(f32(y2 - y0) * d))
                    f32(u + y1)
                  else
                    c1 = f32(0.5 * f32(y2 - y0))
                    c2 = f32(f32(f32(y0 - f32(2.5 * y1)) + f32(2.0 * y2)) - f32(0.5 * y3))
                    c3 = f32(f32(0.5 * f32(y3 - y0)) + f32(1.5 * f32(y1 - y2)))
                    f32(f32(f32(f32(f32(f32(c3 * d) + c2) * d) + c1) * d) + y1)
                  end
              f32(v * 255.0).truncate.clamp(0, 255)
            end
            FFmpeg.table_on(values, f, p)
          end
          nil
        end

        def haldclut(fs, o)
          f, g = fs
          how = Keyed.interp3(o)
          raise Error, "haldclut: clut=first" unless %w[all 1].include?(o.fetch("clut", "all"))

          side = [g.w, g.h].min
          level = Math.cbrt(side).round
          raise Error, "haldclut: a table of #{g.w}x#{g.h}" unless level**3 == side && level >= 2 && level <= 16

          n = level * level
          f.flush
          g.flush
          packed = ["rgb24", "bgr24", *RGBA4]
          raise Error, "haldclut would convert #{g.fmt}" if packed.include?(f.fmt) != packed.include?(g.fmt)

          mine = Keyed.rgb(f)
          other = packed.include?(f.fmt) ? Keyed.rgb(g) : "gbr".chars.map { |c| g.comps.index(c) } # so ffmpeg takes the planes
          outs = mine.map { f.name! }
          f.node!("haldclut", mine.map { |p| f.names[p] } + other.map { |p| g.names[p] }, outs,
                  points: n, **Keyed.between(n, [1.0] * 3, how, [1, n, n * n]))
          mine.zip(outs) { |p, name| f.names[p] = name }
          f
        end

        def smartblur(f, o)
          luma = [FFmpeg.float_option(o, "luma_radius", 1, 0.1, 5), FFmpeg.float_option(o, "luma_strength", 1, -1, 1),
                  FFmpeg.int_option(o, "luma_threshold", 0, -30, 30)]
          # a chroma option that is not given, or is below its range, is the luma one
          chroma = [FFmpeg.float_option(o, "chroma_radius", 0.1 - 1, 0.1 - 1, 5), FFmpeg.float_option(o, "chroma_strength", -2, -2, 1),
                    FFmpeg.int_option(o, "chroma_threshold", -31, -31, 30)]
          chroma = chroma.zip(luma, [0.1, -1, -30]).map { |mine, theirs, least| mine >= least ? mine : theirs }
          f.sub.size.times do |p|
            radius, strength, threshold = p > 0 ? chroma : luma
            f.on([p], "smartblur", radius: radius.to_f, strength: strength.to_f, threshold: threshold)
          end
          nil
        end

        def sab(f, o)
          luma = [FFmpeg.float_option(o, "luma_radius", 1, 0.1, 4), FFmpeg.float_option(o, "luma_pre_filter_radius", 1, 0.1, 2),
                  FFmpeg.float_option(o, "luma_strength", 1, 0.1, 100)]
          chroma = [["chroma_radius", 4], ["chroma_pre_filter_radius", 2], ["chroma_strength", 100]].map do |k, hi|
            FFmpeg.float_option(o, k, 0.1 - 1, 0.1 - 1, hi)
          end
          chroma = chroma.zip(luma).map { |mine, theirs| mine >= 0.1 ? mine : theirs }
          f.sub.size.times do |p|
            radius, pre, strength = p > 0 ? chroma : luma
            f.on([p], "sab", radius: radius.to_f, pre: pre.to_f, strength: strength.to_f)
          end
          nil
        end
      end

      filter("mergeplanes", ALL, ["mapping", "format", *(0...4).flat_map { |i| ["map#{i}s", "map#{i}p"] }]) { |fs, o| Last.mergeplanes(fs, o) }
      filter("pseudocolor", %w[gray gbrp yuv420p yuv422p yuv444p], %w[c0 c1 c2 c3 index/i preset/p opacity],
             &one { |f, o| Last.pseudocolor(f, o) })
      filter("super2xsai", %w[rgb24 bgr24], [], &one { |f, o| Last.super2xsai(f, o) })
      filter("lut1d", RGBS, %w[file interp], &one { |f, o| Last.lut1d(f, o) })
      filter("haldclut", ["gbrp", "rgb24", "bgr24", *RGBA4, "gbrap"], %w[clut interp eof_action shortest repeatlast]) { |fs, o| Last.haldclut(fs, o) }
      filter("smartblur", ["gray", *P4],
             %w[luma_radius/lr luma_strength/ls luma_threshold/lt chroma_radius/cr chroma_strength/cs chroma_threshold/ct],
             &one { |f, o| Last.smartblur(f, o) })
      filter("sab", %w[yuv420p yuv422p yuv444p],
             %w[luma_radius/lr luma_pre_filter_radius/lpfr luma_strength/ls chroma_radius/cr chroma_pre_filter_radius/cpfr chroma_strength/cs],
             &one { |f, o| Last.sab(f, o) })
    end
  end
end
