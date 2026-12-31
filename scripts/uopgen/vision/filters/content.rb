# frozen_string_literal: true
# The rest of scripts/vision_ffmpeg_time.py in Ruby: tmix, tmedian, tblend, tlut2, dedot, fieldmatch, zoompan, tile,
# backgroundkey, photosensitivity, signalstats and remap.
require_relative "content_ops"
require_relative "several"
require_relative "time"
require_relative "scale"

module UopGen
  module Vision
    module FFmpeg
      module Content
        module_function

        def f32(x) = Vision.f32(x)

        def tmix(f, o)
          n = FFmpeg.int_option(o, "frames", 3, 1, 1024)
          raise Error, "#{n} frames" if n > 32

          n > 1 ? Several.mix(f.times((1 - n..0).to_a), { "weights" => "1 1 1" }.merge(o), true) : f
        end

        def tmedian(f, o)
          r = FFmpeg.int_option(o, "radius", 1, 1, 127)
          raise Error, "the radius #{r}" if r > 7

          Several.xmedian(f.times((-r..r).to_a, repeat: false, first: r, after: r, late: -r, least: 2 * r + 1), o)
        end

        # tblend and tlut2: the first frame makes none.
        def with_previous(f) = f.times([0, -1], repeat: false, first: 1, least: 2)

        def dedot(f, o)
          what = o.fetch("m", "dotcrawl+rainbows").split("+", -1)
          raise Error, "m=#{o['m']}" if what.any? { |w| !%w[dotcrawl rainbows 0 1 2 3].include?(w) }

          lt, tl, tc, ct = [["lt", 0.079], ["tl", 0.079], ["tc", 0.058], ["ct", 0.019]].map do |k, d|
            f32(f32(FFmpeg.float_option(o, k, d, 0, 1)) * 255.0).to_i
          end
          fs = f.times([-2, -1, 0, 1, 2], least: 2)
          out = fs[2].fork
          rows = [[0, "dotcrawl", %w[dotcrawl 1 3], { spatial: lt, temporal: tl }],
                  *[1, 2].map { |p| [p, "rainbows", %w[rainbows 2 3], { temporal: tc, least: ct }] }]
          rows.each do |p, name, on, a|
            next if (on & what).empty?

            fs[0].on([p], name, others: fs.drop(1), **a)
            out.names[p] = fs[0].names[p]
          end
          out
        end

        def fieldmatch(f, o)
          if FFmpeg.choice(o, "combmatch", "sc", { "none" => 0, "0" => 0, "sc" => 1, "1" => 1, "full" => 2, "2" => 2 }) != 0
            raise Error, "combmatch looks for combs in what it made: only combmatch=none"
          end
          FFmpeg.choice(o, "mode", "pc_n", %w[pc 0 pc_n 1 pc_u 2 pc_n_ub 3].to_h { |m| [m, 0] })
          raise Error, "ppsrc is not supported" if Text.switch(o.fetch("ppsrc", "0"))
          if FFmpeg.choice(o, "combdbg", "none", { "none" => 0, "0" => 0, "pcn" => 1, "1" => 1, "pcnub" => 2, "2" => 2 }) != 0
            raise Error, "combdbg is not supported"
          end

          order = FFmpeg.choice(o, "order", "auto", { "auto" => -1, "-1" => -1, "bff" => 0, "0" => 0, "tff" => 1, "1" => 1 })
          order = f.interlaced == "bff" ? 0 : 1 if order < 0
          field = FFmpeg.choice(o, "field", "auto", { "auto" => -1, "-1" => -1, "bottom" => 0, "0" => 0, "top" => 1, "1" => 1 })
          field = order if field < 0
          y0 = FFmpeg.int_option(o, "y0", 0, 0, 2**31 - 1)
          y1 = FFmpeg.int_option(o, "y1", 0, 0, 2**31 - 1)
          chroma = Text.switch(o.fetch("mchroma", "1"))
          if f.w < 17 || (0...f.sub.size).any? { |p| f.size(p)[0].odd? || f.size(p)[0] < 8 }
            raise Error, "#{f.w}x#{f.h}: a plane of an odd height (its comparison reads a row that it did not write), or a small frame"
          end
          raise Error, "the height #{f.h} of #{f.fmt}" if f.sub.any? { |_, sh| f.h & ((1 << sh) - 1) != 0 }

          fs = f.times([-1, 0, 1])
          fs.each(&:flush)
          out = fs[1].fork
          names = out.sub.map { out.name! }
          out.node!("fieldmatch", fs.flat_map { |g| (0...3).map { |p| g.names[p] } }, names,
                    field: field, other: field != order ? 1 : 0, y0: y0, y1: y1, planes: chroma ? 3 : 1,
                    shifts: (0...3).flat_map { |p| out.sub[p] }, width: f.w)
          out.names = names
          Time_.marked(out, nil)
        end

        PER_FRAME = %w[in on duration pduration in_time it out_time time ot frame pzoom px py].freeze
        NAMED = { "qcif" => [176, 144], "cif" => [352, 288], "vga" => [640, 480], "svga" => [800, 600], "hd480" => [852, 480],
                  "hd720" => [1280, 720], "hd1080" => [1920, 1080] }.freeze

        # vf_zoompan.c with d=1 and expressions that are the same for every frame: a part of the frame, resized by bicubic.
        def zoompan(f, o)
          raise Error, "zoompan: the times of the frames are not known here" if !f.timing || !f.view.empty? || f.several

          source = Rational(f.timing[1], f.timing[0])
          if Time_.rate(o.fetch("fps", "25"), source) != source
            raise Error, "zoompan: fps other than the video's, which would give the frames other times"
          end

          size = o.fetch("s", "hd720")
          got = NAMED[size] || size.split("x", -1).grep(/\A\d+\z/).map(&:to_i)
          raise Error, "zoompan: the size #{size}" if got.size != 2 || (size.split("x", -1).size != 2 && !NAMED.key?(size))

          w, h = got
          raise Error, "zoompan: the size #{w}x#{h}" unless w > 0 && w <= 4096 && h > 0 && h <= 4096

          sw = f.sub.map { |s| s[0] }.max
          sh = f.sub.map { |s| s[1] }.max
          env = [*PER_FRAME, "sar", "dar"].to_h { |k| [k, Float::NAN] }
          env.merge!({ "in_w" => f.w, "iw" => f.w, "in_h" => f.h, "ih" => f.h, "out_w" => w, "ow" => w, "out_h" => h, "oh" => h,
                       "a" => f.w.to_f / f.h, "hsub" => 1 << sw, "vsub" => 1 << sh, "zoom" => 1.0, "x" => 0.0, "y" => 0.0 }
                     .transform_values(&:to_f))
          e = [["z", "zoom", "1"], ["x", "x", "0"], ["y", "y", "0"], ["d", "d", "90"]].to_h do |k, long, d|
            [k, Text::Expression.new(o.fetch(k) { o.fetch(long, d) }, env.keys)]
          end
          used = e.values.flat_map { |x| x.used.to_a }.uniq & [*PER_FRAME, "sar", "dar"]
          raise Error, "zoompan: #{used.sort.join(', ')}, which is not the same for every frame" unless used.empty?

          d = e["d"].call(env)
          raise Error, "zoompan: d other than 1" unless d >= 1 && d < 2

          zoom = [[e["z"].call(env), 1.0].max, 10.0].min
          env["zoom"] = zoom
          cw = FFmpeg.whole(f.w * (1.0 / zoom), "the width")
          ch = FFmpeg.whole(f.h * (1.0 / zoom), "the height")
          dx = [[e["x"].call(env), 0.0].max, [f.w - cw, 0].max.to_f].min
          env["x"] = dx
          dy = [[e["y"].call(env), 0.0].max, [f.h - ch, 0].max.to_f].min
          if e["x"].used.include?("y") || e["z"].used.include?("x") || e["z"].used.include?("y")
            raise Error, "zoompan: an expression of a value that is not set yet"
          end

          x = FFmpeg.whole(dx, "x") & ~((1 << sw) - 1)
          y = FFmpeg.whole(dy, "y") & ~((1 << sh) - 1)
          f.lines.zip(f.sub) { |own, (a, b)| own << "crop #{y >> b} #{x >> a} #{-(-ch >> b)} #{-(-cw >> a)}" }
          f.w = cw
          f.h = ch
          f.scale(f.fmt, w, h, "bicubic")
          nil
        end

        def layout(o)
          w, _, h = o.fetch("layout", "6x5").partition("x")
          w = Time_.whole(w)
          h = Time_.whole(h)
          raise Error, "the layout #{o['layout']}" unless w * h > 0 && w * h <= 256

          [w, h]
        end

        def tile(f, o)
          cols, rows = layout(o)
          n = FFmpeg.int_option(o, "nb_frames", 0, 0, 2**31 - 1)
          n = cols * rows if n == 0
          margin = FFmpeg.int_option(o, "margin", 0, 0, 1024)
          padding = FFmpeg.int_option(o, "padding", 0, 0, 1024)
          if n > cols * rows || FFmpeg.int_option(o, "overlap", 0, 0, 2**31 - 1) != 0 || FFmpeg.int_option(o, "init_padding", 0, 0, 2**31 - 1) != 0
            raise Error, "overlap, init_padding, or more frames than places"
          end
          raise Error, "places that nothing is written to" if n < cols * rows && !(margin != 0 || padding != 0)

          c = Places.fill(f, Text.colour(o.fetch("color", "black")))
          sw, sh = f.sub[-1]
          at = (0...n).map { |i| [margin + (f.w + padding) * (i % cols), margin + (f.h + padding) * (i / cols)] }
          if at.any? { |x, y| x % (1 << sw) != 0 || y % (1 << sh) != 0 } || f.w % (1 << sw) != 0 || f.h % (1 << sh) != 0
            raise Error, "odd positions"
          end

          w, h = [[f.w, cols], [f.h, rows]].map { |s, k| (s + padding) * k - padding + 2 * margin }
          fs = f.times((0...n).to_a, repeat: false, step: n, after: n - 1, full: true)
          out = fs[0]
          f.sub.each_with_index do |(a, b), p|
            out.on([p], "pad", x: at[0][0] >> a, y: at[0][1] >> b, width: -(-w >> a), height: -(-h >> b), value: c[p])
            at.drop(1).zip(fs.drop(1)) { |(x, y), g| out.on([p], "overlay", others: [g], x: x >> a, y: y >> b) }
          end
          out.w = w
          out.h = h
          out
        end

        def photosensitivity(f, o)
          n = FFmpeg.int_option(o, "frames", 30, 2, 240)
          skip = FFmpeg.int_option(o, "skip", 1, 1, 1024)
          mult = f32(FFmpeg.float_option(o, "threshold", 1, 0.1, 3.4e38))
          bypass = Text.switch(o.fetch("bypass", "0")) ? 1 : 0
          threshold = f32(f32(f32(8 * 8 * 4 * 256 * n) * mult) / 128.0)
          raise Error, "a threshold of #{Kernel.format('%g', threshold)}: 2^30 or more" unless threshold < 2**30

          h, w = f.size(0)
          raise Error, "#{w}x#{h}: 2^23 pixels or more" if w * h >= 2**23

          last = Array.new(3) { f.state([h, w]) }
          ages = Array.new(2) { f.state([1, n - 1]) }
          seen = f.state([1, 1])
          states = [*last, *ages, seen]
          f.flush
          outs = Array.new(3) { f.name! }
          f.node!("photosensitivity", [*f.names, *states.map(&:first)], [*outs, *states.map(&:last)],
                  frames: n, threshold: threshold.to_i, skip: skip, bypass: bypass)
          f.names = outs
          nil
        end

        CHECKS = { "tout" => 0, "0" => 0, "vrep" => 1, "1" => 1, "brng" => 2, "2" => 2 }.freeze

        def signalstats(f, o)
          raise Error, "without out it only measures, and the pixels stay as they are" if !o.key?("out") || o["out"] == "-1"

          out = FFmpeg.choice(o, "out", "brng", CHECKS)
          r, g, b = Text.colour(o.fetch("c", "yellow"))
          paint = [((66 * r + 129 * g + 25 * b + 128) >> 8) + 16, ((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128,
                   ((112 * r - 94 * g - 18 * b + 128) >> 8) + 128]
          f.flush
          outs = Array.new(3) { f.name! }
          f.node!("signalstats", f.names, outs, check: out, shift: f.sub[1].dup, colour: paint)
          f.names = outs
          nil
        end

        def backgroundkey(f, o)
          threshold, similarity, blend = [["threshold", 0.08], ["similarity", 0.1], ["blend", 0]].map do |k, d|
            f32(FFmpeg.float_option(o, k, d, 0, 1))
          end
          sw, sh = f.sub[1]
          h, w = f.size(0)
          most = (w * h + 2 * (w >> sw) * (h >> sh)) * 255
          states = [*(0...3).map { |p| f.state(f.size(p)) }, f.state([1, 1])]
          f.flush
          out = f.name!
          f.node!("backgroundkey", [*f.names[0, 3], *states.map(&:first)], [out, *states.map(&:last)],
                  shift: [sw, sh], least: f32(f32(765) * similarity).to_i, blend: blend, limit: f32(f32(most) * threshold))
          f.names = [*f.names[0, 3], out]
          nil
        end

        # vf_remap.c: the colour of the pixels that are not mapped, for each component.
        def remap_fill(f, rgba)
          r, g, b, a = rgba
          return f.comps.chars.map { |c| rgba["rgba".index(c)] } if f.comps.include?("r")

          fix = ->(x) { (x * 1024 + 0.5).to_i }
          yuv = [(fix.(0.21260 * 219 / 255) * r + fix.(0.71520 * 219 / 255) * g + fix.(0.07220 * 219 / 255) * b + 512 + (16 << 10)) >> 10,
                 ((-fix.(0.11457 * 224 / 255) * r - fix.(0.38543 * 224 / 255) * g + fix.(0.5 * 224 / 255) * b + 511) >> 10) + 128,
                 ((fix.(0.5 * 224 / 255) * r - fix.(0.45415 * 224 / 255) * g - fix.(0.04585 * 224 / 255) * b + 511) >> 10) + 128]
          [*yuv, a].first(f.comps.size)
        end

        def remap(fs, o)
          raise Error, "three inputs" if fs.size != 3

          source, x, y = fs
          gray = FFmpeg.choice(o, "format", "color", { "color" => 0, "0" => 0, "gray" => 1, "1" => 1 })
          wanted = gray != 0 ? ["gray"] : %w[yuv444p yuva444p rgb24 bgr24 argb abgr rgba bgra gbrp gbrap]
          raise Error, "remap would convert #{source.fmt}" unless wanted.include?(source.fmt)
          raise Error, "the maps must be gray16le, not #{x.fmt} and #{y.fmt}" if x.fmt != "gray16le" || y.fmt != "gray16le"
          raise Error, "the two maps must be of one size" if [x.w, x.h] != [y.w, y.h]
          if (x.sources != source.sources || y.sources != source.sources) && source.sources != Set[0]
            raise Error, "the source must be of the first input"
          end

          fs.each(&:flush)
          out = source.fork
          out.be(source.fmt, x.w, x.h)
          outs = source.names.map { out.name! }
          out.node!("remap", [*source.names, *x.names, *y.names], outs, fill: remap_fill(source, Text.colour(o.fetch("fill", "black"))))
          out.names = outs
          out
        end
      end

      filter("tmix", ALL, %w[frames weights scale planes], &one { |f, o| Content.tmix(f, o) })
      filter("tmedian", PLANAR, %w[radius planes percentile], &one { |f, o| Content.tmedian(f, o) })
      filter("tblend", PLANAR, FILTERS["blend"][1][0...-3], &one { |f, o| Several.blend(Content.with_previous(f), o) })
      filter("tlut2", PLANAR, FILTERS["lut2"][1][0, 4], &one { |f, o| Several.lut2(Content.with_previous(f), o) })
      filter("dedot", P4, %w[m lt tl tc ct], &one { |f, o| Content.dedot(f, o) })
      filter("fieldmatch", %w[yuv420p yuv422p yuv444p], %w[order mode ppsrc field mchroma y0 y1 combmatch combdbg],
             &one { |f, o| Content.fieldmatch(f, o) })
      filter("zoompan", ["gray", *P4, "gbrp"], %w[zoom/z x y d s fps], &one { |f, o| Content.zoompan(f, o) })
      filter("tile", ALL, %w[layout nb_frames margin padding color overlap init_padding], &one { |f, o| Content.tile(f, o) })
      filter("backgroundkey", %w[yuva420p yuva422p yuva444p gbrap], %w[threshold similarity blend],
             &one { |f, o| Content.backgroundkey(f, o) })
      filter("photosensitivity", %w[rgb24 bgr24], %w[frames/f threshold/t skip bypass], &one { |f, o| Content.photosensitivity(f, o) })
      filter("signalstats", %w[yuv420p yuv422p yuv444p yuv440p], %w[stat out c/color], &one { |f, o| Content.signalstats(f, o) })
      filter("remap", [*RGBA.keys, "rgb24", "bgr24", "gbrp", "gbrap", "gray", "yuv444p", "yuva444p", "gray16le"], %w[format fill]) do |fs, o|
        Content.remap(fs, o)
      end
    end
  end
end
