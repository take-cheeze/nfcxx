# frozen_string_literal: true
# ffmpeg's video sources whose picture does not change with time, constants in the model.
# picture(name, args, fmt, layout) -> [[w, h], planes (flat Arrays with [h, w]), full, matrix, seconds or nil]
require "fiddle"

module UopGen
  module Vision
    module Sources
      T = FFmpeg::T
      COMMON = %w[size/s rate/r duration/d sar].freeze
      YUV = %w[yuv420p yuv422p yuv440p yuv444p].freeze
      RGB = %w[rgba argb bgra abgr bgr24 rgb24 gbrp].freeze
      # name => [positional options, the formats it can draw in; a single one needs no format=... behind it]
      SOURCES = {
        "color" => [["color/c", *COMMON], ["gray", *YUV, "yuva420p", "yuva422p", "yuva444p", *RGB, "gbrap"]],
        "smptebars" => [COMMON, YUV], "smptehdbars" => [COMMON, YUV], "pal75bars" => [COMMON, YUV], "pal100bars" => [COMMON, YUV],
        "rgbtestsrc" => [[*COMMON, "complement/co"], RGB],
        "yuvtestsrc" => [COMMON, ["yuv444p"]],
        "haldclutsrc" => [["level", "rate/r", "duration/d", "sar"], %w[rgb24 bgr24 rgba bgra argb abgr gbrp gbrap]],
        "colorchart" => [["rate/r", "duration/d", "sar", "patch_size", "preset"], ["gbrp"]],
        "zoneplate" => [[*COMMON, "precision", "xo", "yo", "to", "k0", "kx", "ky", "kt", "kxt", "kyt", "kxy", "kx2", "ky2",
                         "kt2", "ku", "kv"], ["yuv444p"]]
      }.merge(
        "nullsrc" => [COMMON, ["gray", *YUV, *RGB]],
        "colorspectrum" => [[*COMMON, "type"], ["gbrpf32le"]]).freeze
      # the most pixels of a picture: it is a constant of the C program
      MOST = 1 << 20

      module_function

      def int(o, key, default, lo = -2**31, hi = 2**31 - 1)
        v = o.fetch(key, default.to_s)
        n = begin
          Integer(v, 10)
        rescue ArgumentError, TypeError
          raise Error, "#{key}=#{v}: a whole number"
        end
        raise Error, "#{key}=#{n}" unless n >= lo && n <= hi

        n
      end

      # The frame rate of a source, a fraction.
      def rate(o)
        text = o.fetch("rate", "25")
        named = { "ntsc" => "30000/1001", "pal" => "25", "film" => "24", "ntsc-film" => "24000/1001" }
        r = begin
          Rational(named.fetch(text, text))
        rescue ArgumentError, ZeroDivisionError
          raise Error, "the rate #{text}"
        end
        raise Error, "the rate #{text}" if r <= 0

        r
      end

      def seconds(o)
        text = o["duration"]
        return nil if text.nil? || text == "-1"

        begin
          Float(text)
        rescue ArgumentError
          raise Error, "the duration #{text}: in seconds"
        end
      end

      def read(name, args) = T.options(name, args, SOURCES.fetch(name)[0])

      # A plane: its bytes as one flat Array, row after row.
      Plane = Struct.new(:data, :h, :w) do
        def fill(top, rows, left, cols, v)
          rows = [rows, h - top].min
          cols = [cols, w - left].min
          return if cols <= 0

          line = [v] * cols
          (top...(top + rows)).each { |y| data[y * w + left, cols] = line }
        end
      end

      # draw_bar of vsrc_testsrc.c, which fills one row of a bar of no height, too.
      def bar(planes, sub, color, x, y, w, h, size)
        wide, high = size
        x, y = [x, wide - 1].min, [y, high - 1].min
        w, h = [[w, wide - x].min, 0].max, [[h, high - y].min, 0].max
        planes.each_with_index do |plane, p|
          sw, sh = p == 1 || p == 2 ? sub[p] : [0, 0]
          px, pw, py, ph = x >> sw, -(-w >> sw), y >> sh, -(-h >> sh)
          plane.fill(py, [ph, 1].max, px, pw, color[p])
        end
      end

      def align(x, bits) = ((x + (1 << bits) - 1) >> bits) << bits

      RAINBOW = [[180, 128, 128], [162, 44, 142], [131, 156, 44], [112, 72, 58], [84, 184, 198], [65, 100, 212], [35, 212, 114]].freeze
      RAINBOW100 = [[235, 128, 128], [210, 16, 146], [170, 166, 16], [145, 54, 34], [106, 202, 222], [81, 90, 240], [41, 240, 110]].freeze
      RAINBOWHD = [[180, 128, 128], [168, 44, 136], [145, 147, 44], [133, 63, 52], [63, 193, 204], [51, 109, 212], [28, 212, 120]].freeze
      WOBNAIR = [[35, 212, 114], [19, 128, 128], [84, 184, 198], [19, 128, 128], [131, 156, 44], [19, 128, 128], [180, 128, 128]].freeze

      def bars(name, planes, sub, size)
        w, h = size
        sw, sh = sub[1]
        draw = ->(color, x, y, bw, bh) { bar(planes, sub, color, x, y, bw, bh, size) }
        if name == "pal75bars" || name == "pal100bars"
          r_w = align((w + 7).div(8), sw)
          colors = name == "pal75bars" ? [[235, 128, 128], *RAINBOW[1..]] : RAINBOW100
          [*colors, [16, 128, 128]].each_with_index { |c, i| draw.(c, i * r_w, 0, r_w, h) }
          return
        end
        if name == "smptebars"
          r_w, r_h = align((w + 6).div(7), sw), align((h * 2).div(3), sh)
          w_h = align((h * 3).div(4) - r_h, sh)
          p_w, p_h = align((r_w * 5).div(4), sw), h - w_h - r_h
          7.times do |i|
            draw.(RAINBOW[i], i * r_w, 0, r_w, r_h)
            draw.(WOBNAIR[i], i * r_w, r_h, r_w, w_h)
          end
          x, y = 0, r_h + w_h
          [[57, 156, 97], [235, 128, 128], [44, 171, 147]].each do |c|
            draw.(c, x, y, p_w, p_h)
            x += p_w
          end
          tmp = align(5 * r_w - x, sw)
          draw.([16, 128, 128], x, y, tmp, p_h)
          x += tmp
          tmp = align((r_w / 3.0).to_i, sw)
          [[7, 128, 128], [16, 128, 128], [24, 128, 128]].each do |c|
            draw.(c, x, y, tmp, p_h)
            x += tmp
          end
          draw.([16, 128, 128], x, y, w - x, p_h)
          return
        end
        d_w, r_h = align(w.div(8), sw), align((h * 7).div(12), sh)
        draw.([104, 128, 128], 0, 0, d_w, r_h)
        x = d_w
        r_w = align((((w + 3).div(4)) * 3).div(7), sw)
        7.times do |i|
          draw.(RAINBOWHD[i], x, 0, r_w, r_h)
          x += r_w
        end
        draw.([104, 128, 128], x, 0, w - x, r_h)
        y, r_h = r_h, align(h.div(12), sh)
        draw.([188, 154, 16], 0, y, d_w, r_h)
        x = d_w
        draw.([57, 156, 97], x, y, r_w, r_h)
        x += r_w
        tmp = r_w * 6
        draw.(RAINBOWHD[0], x, y, tmp, r_h)
        x += tmp
        l_w = x
        draw.([32, 240, 118], x, y, w - x, r_h)
        y += r_h
        draw.([219, 16, 138], 0, y, d_w, r_h)
        x = d_w
        draw.([44, 171, 147], x, y, r_w, r_h)
        x += r_w
        0.step(tmp - 1, 1 << sw) do |i|
          draw.([(i * 255).div(tmp), 128, 128], x, y, 1 << sw, r_h)
          x += 1 << sw
        end
        draw.([63, 102, 240], x, y, w - x, r_h)
        y += r_h
        draw.([49, 128, 128], 0, y, d_w, h - y)
        x = d_w
        [[[16, 128, 128], align((r_w * 3).div(2), sw)], [[235, 128, 128], align(r_w * 2, sw)],
         [[16, 128, 128], align((r_w * 5).div(6), sw)]].each do |c, part|
          draw.(c, x, y, part, h - y)
          x += part
        end
        tmp = align(r_w.div(3), sw)
        [[12, 128, 128], [16, 128, 128], [20, 128, 128], [16, 128, 128], [25, 128, 128]].each do |c|
          draw.(c, x, y, tmp, h - y)
          x += tmp
        end
        r_w = l_w - x
        draw.([16, 128, 128], x, y, r_w, h - y)
        x += r_w
        draw.([49, 128, 128], x, y, w - x, h - y)
      end

      REFERENCE = <<~T.split.map(&:to_i).freeze
        115 82 68 194 150 130 98 122 157 87 108 67 133 128 177 103 189 170 214 126 44 80 91 166 193 90 99 94 60 108 157 188 64
        224 163 46 56 61 150 70 148 73 175 54 60 231 199 31 187 86 149 8 133 161 243 243 242 200 200 200 160 160 160 122 122 121 85 85 85 52 52 52
      T
      SKINTONES = <<~T.split.map(&:to_i).freeze
        54 38 43 105 43 42 147 43 43 77 41 42 134 43 41 201 134 118 59 41 41 192 103 76 208 156 141 152 82 61 162 132 118
        212 171 150 205 91 31 164 100 55 204 136 95 178 142 116 210 152 108 217 167 131 206 166 126 208 163 97 245 180 0 212 184 125
        179 165 150 196 184 105
      T

      class Libm
        def initialize
          lib = Fiddle.dlopen("libm.so.6")
          @sinf = Fiddle::Function.new(lib["sinf"], [Fiddle::TYPE_FLOAT], Fiddle::TYPE_FLOAT)
          @lrintf = Fiddle::Function.new(lib["lrintf"], [Fiddle::TYPE_FLOAT], Fiddle::TYPE_LONG)
        end

        def sinf(x) = @sinf.call(x)
        def lrintf(x) = @lrintf.call(x)
      end

      def zoneplate(o, size)
        w, h = size
        bits = int(o, "precision", 10, 4, 16)
        k = %w[xo yo to k0 kx ky kt kxt kyt kxy kx2 ky2 kt2 ku kv].to_h { |n| [n, int(o, n, 0)] }
        raise Error, "a phase that changes with time" if %w[kt kxt kyt kt2].any? { |n| k[n] != 0 }
        raise Error, "a width of 1" if w < 2

        libm = Libm.new
        n = 1 << bits
        half = 0.5
        lut = (0...n).map do |i|
          s = Vision.f32(libm.sinf(2 * Math::PI * i / n))
          libm.lrintf(Vision.f32(255.0 * Vision.f32(half + Vision.f32(half * s))))
        end
        wrap = ->(v) { (v + 2**31) % 2**32 - 2**31 }
        planes = [0, k["ku"], k["kv"]].map { Array.new(w * h, 0) }
        h.times do |j|
          y = j - h.div(2) - k["yo"]
          aky = wrap.(k["ky"] * (j + 1))
          ky2 = wrap.(k["ky2"] * y * y)
          nky2 = wrap.((ky2 <=> 0) * ky2.abs.div(h))
          w.times do |i|
            x = i - w.div(2) - k["xo"]
            akx = wrap.(k["kx"] * (i + 1))
            akxy = wrap.(wrap.(k["kxy"] * y * (0xffff.div(w.div(2)))) * (x + 1))
            phase = wrap.(k["k0"] + akx + aky + (akxy >> 16) + (wrap.(k["kx2"] * x * x * (0xffff.div(w))) >> 16) + nky2)
            [0, k["ku"], k["kv"]].each_with_index { |add, p| planes[p][j * w + i] = lut[wrap.(phase + add) & (n - 1)] }
          end
        end
        planes.map { |d| Plane.new(d, h, w) }
      end

      # What drawutils makes of a colour, for each plane (its fill).
      def fill(comps, sub, rgba)
        r, g, b = rgba[0, 3].map { |v| v / 255.0 }
        return comps.chars.map { |c| "rgba".chars.zip(rgba).to_h.fetch(c) } if comps.include?("r")

        kr, kg, kb = 0.299, 0.587, 0.114
        y = kr * r + kg * g + kb * b
        yuv = [y * 219 / 255 + 16.0 / 255, (b - y) / (2 * (1 - kb)) * 224 / 255 + 128.0 / 255,
               (r - y) / (2 * (1 - kr)) * 224 / 255 + 128.0 / 255]
        [*yuv.map { |v| (v * 255 + 0.5).to_i }, rgba[3]][0, sub.size]
      end

      # vsrc_testsrc.c's colorspectrum, whose floats are single ones, every operation rounded
      def colorspectrum(o, w, h)
        type = { "black" => 0, "0" => 0, "white" => 1, "1" => 1, "all" => 2, "2" => 2 }[o.fetch("type", "black")]
        raise Error, "type=#{o['type']}" if type.nil?
        raise Error, "a picture one pixel wide or high" if w < 2 || h < 2

        f = ->(x) { Vision.f32(x) }
        wm, hm = w - 1.0, h - 1.0
        hue = (0...w).map do |x|
          c0 = f.(x / wm)
          [0.0, 4.0, 2.0].map do |add|
            m = f.(f.(f.(c0 * 6.0) + add).remainder(6.0))
            v = f.(f.(f.(m - 3.0).abs) - 1.0).clamp(0.0, 1.0)
            f.(f.(v * v) * f.(3.0 - f.(2.0 * v)))
          end
        end
        planes = Array.new(3) { Array.new(w * h, 0.0) }
        h.times do |y|
          yh = f.(y / hm)
          c1 = case type
               when 2 then yh > 0.5 ? f.(2.0 * f.(yh - 0.5)) : f.(1.0 - f.(2.0 * yh))
               when 1 then f.(1.0 - yh)
               else yh
               end
          c3 = type == 1 ? 1.0 : type == 2 && yh <= 0.5 ? 1.0 : 0.0
          keep = f.(1.0 - c1)
          w.times do |x|
            r, g, b = hue[x].map { |v| f.(f.(c3 * c1) + f.(v * keep)) }
            planes[0][y * w + x], planes[1][y * w + x], planes[2][y * w + x] = g, b, r
          end
        end
        planes.map { |d| Plane.new(d, h, w) }
      end

      def picture(name, args, fmt, layout)
        o = read(name, args)
        rate(o)
        raise Error, "a sample aspect ratio" unless %w[1 1/1 1:1].include?(o.fetch("sar", "1"))

        sub, comps = layout[0], layout[1]
        pw = nil
        case name
        when "haldclutsrc"
          level = int(o, "level", 6, 2, 16)
          w = h = level**3
        when "colorchart"
          pw, ph = FFmpeg.parse_size(o.fetch("patch_size", "64x64"))
          raise Error, "patches that are not square" if pw != ph # the rectangles are pw x pw in a frame of 4 * ph rows

          w, h = 6 * pw, 4 * ph
        else
          w, h = FFmpeg.parse_size(o.fetch("size", "320x240"))
        end
        full = matrix = nil
        if name == "color"
          sw = sub.map { |s| s[0] }.max
          sh = sub.map { |s| s[1] }.max
          w, h = w >> sw << sw, h >> sh << sh
        end
        raise Error, "a source of #{w}x#{h} pixels" if w * h > MOST
        raise Error, "an empty picture" if w == 0 || h == 0

        plane = lambda do |p|
          sw, sh = sub[p]
          ph_, pw_ = -(-h >> sh), -(-w >> sw)
          Plane.new(Array.new(ph_ * pw_, 0), ph_, pw_)
        end
        planes = (0...sub.size).map { |p| plane.(p) }
        case name
        when "nullsrc" # memory that was not written: only what writes all of it may follow (graph.rb)
        when "colorspectrum"
          planes = colorspectrum(o, w, h)
        when "color"
          planes.zip(fill(comps, sub, T.colour(o.fetch("color", "black")))) { |p, v| p.data.fill(v) }
        when "smptebars", "smptehdbars", "pal75bars", "pal100bars"
          bars(name, planes, sub, [w, h])
          matrix = name == "smptehdbars" ? "bt709" : "bt601"
          full = name.start_with?("pal") ? false : nil
        when "rgbtestsrc"
          complement = T.switch(o.fetch("complement", "0"))
          want = complement ? { "r" => [0, 3, 5], "g" => [1, 2, 5], "b" => [1, 3, 4] } : { "r" => [0], "g" => [1], "b" => [2] }
          planes.zip(comps.chars) do |p, comp|
            next p.data.fill(255) if comp == "a"

            h.times do |y|
              part = complement ? [(6 * y).div(h), 5].min : [(3 * y).div(h), 2].min
              next unless want.fetch(comp).include?(part)

              p.data[y * w, w] = (0...w).map { |x| (256 * x).div(w) }
            end
          end
        when "yuvtestsrc"
          third = h.div(3)
          c = (0...w).map { |x| (256 * x).div(w) }
          planes.each { |p| p.data.fill(128) }
          [[0, 0, third], [1, third, 2 * third], [2, 2 * third, h]].each do |p, from, to|
            (from...to).each { |y| planes[p].data[y * w, w] = c }
          end
        when "haldclutsrc"
          n = level * level
          scale = Vision.f32(255.0 / (n - 1))
          v = (0...n).map { |i| [[Vision.f32(i * scale).to_i, 0].max, 255].min }
          planes.zip(comps.chars) do |p, comp|
            next p.data.fill(255) if comp == "a"

            step = { "r" => 1, "g" => n, "b" => n * n }.fetch(comp)
            p.data.replace((0...n**3).map { |at| v[at.div(step) % n] })
          end
        when "colorchart"
          preset = { "reference" => 0, "0" => 0, "skintones" => 1, "1" => 1 }[o.fetch("preset", "0")]
          raise Error, "preset=#{o['preset']}" if preset.nil?

          table = preset != 0 ? SKINTONES : REFERENCE
          planes.zip(comps.chars) do |p, comp|
            i = "rgb".index(comp)
            data = []
            4.times do |r|
              row = []
              6.times { |c| row.concat([table[(r * 6 + c) * 3 + i]] * pw) }
              pw.times { data.concat(row) }
            end
            p.data.replace(data)
          end
        else
          planes = zoneplate(o, [w, h])
          full = true
        end
        [[w, h], planes, full, matrix, seconds(o)]
      end
    end
  end
end
