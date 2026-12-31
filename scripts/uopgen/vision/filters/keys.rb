# frozen_string_literal: true
# Alpha and keys: alphaextract, alphamerge, colorkey, colorhold, lumakey, hsvkey, hsvhold, despill (scripts/vision_filters_key.py
# and scripts/vision_ffmpeg_key.py; `chromakey` is of the warps). The rest of those two files is not here.
require_relative "options"
require_relative "places"
require_relative "xfade" # Ops::Libm

module UopGen
  module Vision
    module Ops
      module_function

      # How far a colour is from the key: table[its distance squared - first, and what is outside of the table].
      def off(g, planes, a)
        n = nil
        planes.zip(a["color"]).each do |v, key|
          d = g.add(v, -key)
          d = g.make(d, 0, [d.lo**2, d.hi**2].max, "Mul", g.int(d), g.int(d))
          n = n.nil? ? d : g.add(n, d)
        end
        g.table(a["table"], g.clamp(g.add(n, -a["first"]), 0, a["table"].size - 1))
      end

      Nodes.written("colorkey", %w[color table first]) { |g, planes, a| [Ops.off(g, planes, a)] }

      Nodes.written("colorhold", %w[color table first]) do |g, planes, a|
        t = Ops.off(g, planes, a)
        grey = g.mul(g.div(g.sum(planes.map { |v| [v, 1] }), 3), t)
        rest = g.add(g.mul(t, -1), 255)
        planes.map do |v|
          s = g.clamp(g.shr(g.add(g.add(grey, g.mul(v, rest)), 127), 8))
          g.where("Greater", t, 0, s, v)
        end
      end

      # alpha[luma], or the old alpha where that is -1.
      Nodes.written("lumakey", %w[alpha]) do |g, planes, a|
        y, old = planes
        t = g.table(a["alpha"], y)
        [g.clamp(g.where("Equal", t, -1, old, t))]
      end

      # How far the pixels are from a colour in HSV, 0 to 255. saturation and hue (its cosine to the key's): tables over (u, v).
      def hsv_far(g, y, u, v, a)
        at = g.sum([[u, 256], [v, 1]])
        sat = g.real_table(a["saturation"], at)
        cos = g.real_table(a["hue"], at)
        val = g.real_table(a["value"], y)
        s_key, v_key, near, blend = a["key"].map { |k| Vision.f32(k) }
        d = sat.square * val.square
        d += Vision.f32(Vision.f32(s_key * s_key) * Vision.f32(v_key * v_key))
        d -= sat * 2.0 * val * s_key * v_key * cos
        d = (d + (val - v_key).square).max(0).sqrt
        zero = g.flat(y.h, y.w, 0)
        full = g.flat(y.h, y.w, 255)
        full = (((d - near) / blend).clip(0, 1) * 255.0).byte if blend != 0
        g.above(near, d, zero, full)
      end

      # The chroma for each pixel of the luma.
      def wide(g, v, like, hsub, vsub)
        g.pick(g.pick(v, 2, (0...like.h).map { |i| i >> vsub }), 3, (0...like.w).map { |i| i >> hsub })
      end

      HSV_ATTRS = %w[saturation hue value key shrink].freeze

      Nodes.written("hsvkey", HSV_ATTRS) do |g, planes, a|
        y, u, v = planes
        hsub, vsub = a["shrink"]
        wu = Ops.wide(g, u, y, hsub, vsub)
        [Ops.hsv_far(g, y, wu, Ops.wide(g, v, y, hsub, vsub), a)]
      end

      Nodes.written("hsvhold", HSV_ATTRS) do |g, planes, a|
        hsub, vsub = a["shrink"]
        luma = planes[0]
        h = luma.h >> vsub
        w = luma.w >> hsub
        y = g.pick(g.pick(luma, 2, 0.step((h << vsub) - 1, 1 << vsub).to_a), 3, 0.step((w << hsub) - 1, 1 << hsub).to_a)
        chroma = planes[1..].map { |c| g.pick(g.pick(c, 2, (0...y.h).to_a), 3, (0...y.w).to_a) }
        t = Ops.hsv_far(g, y, *chroma, a)
        f = (g.real(t) * Vision.f32(1.0 / 255.0)).rsub(1)
        planes[1..].zip(chroma).map do |whole, c|
          r = (g.real(g.add(c, -128)) * f + 128.0).byte
          Ops.overlay(g, [whole, g.where("Greater", t, 0, r, c)], 0, 0)
        end
      end

      # R, G, B. screen: which of them is that of the screen.
      Nodes.written("despill", %w[screen mix factor scales brightness alpha]) do |g, planes, a|
        colours = planes.map { |v| g.real(v) / 255 }
        r, green, b = colours
        screen, other = a["screen"] == 2 ? [b, green] : [green, b]
        part = r * Vision.f32(a["mix"])
        spill = (screen - (part + other * Vision.f32(a["factor"]))).max(0)
        light = spill * Vision.f32(a["brightness"])
        out = colours.zip(a["scales"]).map { |c, k| ((c + spill * Vision.f32(k) + light).max(0) * 255.0).byte }
        out << (spill.rsub(1) * 255.0).byte if a["alpha"] != 0
        out
      end
    end

    module FFmpeg
      module Keys
        module_function

        def f32(x) = Vision.f32(x)

        def floats(o, keys, default, lo, hi) = keys.map { |k| f32(FFmpeg.float_option(o, k, default, lo, hi)) }

        def rgb_planes(f) = "rgb".chars.map { |c| f.comps.index(c) }

        def alphaextract(f, _o)
          p = f.comps.index("a")
          f.flush
          name = f.names[p]
          f.be("gray", f.w, f.h)
          f.names = [name]
          nil
        end

        def alphamerge(fs, _o)
          f, g = fs
          raise Error, "the inputs are #{f.fmt} and #{g.fmt}, not one with alpha and a gray one" if g.fmt != "gray" || f.comps.count("a") != 1
          raise Error, "the inputs are #{f.w}x#{f.h} and #{g.w}x#{g.h}" if [f.w, f.h] != [g.w, g.h]

          f.flush
          g.flush
          f.names[f.comps.index("a")] = g.names[0]
          f
        end

        def color_key(f, o, name)
          rgb = Text.colour(o.fetch("color", "black"))[0, 3]
          near, blend = floats(o, ["similarity"], 0.01, 0.00001, 1) + floats(o, ["blend"], 0, 0, 1)
          k = blend == 0 ? Float::INFINITY : f32(1.0 / blend)
          t = Array.new(3 * 255**2 + 1) do |n|
            diff = Math.sqrt(n / (255.0 * 255.0 * 3.0))
            k < 10_000 ? (((diff - near) * k).clamp(0, 1) * 255).to_i : (diff > near ? 255 : 0)
          end
          first = [(t.index { |v| v > 0 } || 0) - 1, 0].max
          last = t[-1] == 255 ? t.index(255) : t.size - 1
          raise Error, "#{name}: a blend of #{Kernel.format('%g', blend)}" if last - first >= 65_536

          out = name == "colorkey" ? [f.comps.index("a")] : nil
          f.on(rgb_planes(f), name, out: out, color: rgb, table: t[first..last], first: first)
          nil
        end

        def lumakey(f, o)
          at, near, soft = [["threshold", 0], ["tolerance", 0.01], ["softness", 0]].map { |k, d| FFmpeg.float_option(o, k, d, 0, 1) }
          white, black = [at + near, at - near].map { |v| (v * 255).to_i.clamp(0, 255) }
          so = (soft * 255).to_i
          t = (0...256).map do |y|
            if y >= black && y <= white
              0
            elsif y > black - so && y < white + so
              y < black ? 255 - (y - black + so) * 255 / so : (y - white) * 255 / so
            else
              -1
            end
          end
          f.on([0, 3], "lumakey", out: [3], alpha: t)
          nil
        end

        def hsv(f, o, name)
          hue = f32(FFmpeg.float_option(o, "hue", 0, -360, 360))
          sat, val = floats(o, %w[sat val], 0, -1, 1)
          near, blend = floats(o, ["similarity"], 0.01, 0.00001, 1) + floats(o, ["blend"], 0, 0, 1)
          turn = f32(f32(526.0 - hue.abs).remainder(360.0))
          key = f32((hue > 0 ? 1 : -1) * Math::PI * turn / 180.0)
          u = Array.new(65_536) { |i| f32((i >> 8) - 127.5) }
          v = Array.new(65_536) { |i| f32((i & 255) - 127.5) }
          angle = Array.new(65_536) do |i|
            key < 0 ? -key : f32(Ops::Libm.atan2f(u[i], v[i]) + Math::PI)
          end
          den = f32(f32(127.5 * 127.5) * 2.0)
          s = if sat >= 0
                Array.new(65_536) { |i| f32(Math.sqrt(f32(f32(f32(u[i] * u[i]) + f32(v[i] * v[i])) / den))) }
              else
                [-sat] * 65_536
              end
          step = f32(1.0 / 255.0)
          y = val >= 0 ? Array.new(256) { |i| f32(step * i) } : [-val] * 256
          hues = angle.map { |x| Ops::Libm.cosf(f32(key.abs - x)) }
          f.on([0, 1, 2], name, out: name == "hsvkey" ? [3] : [1, 2], saturation: s, hue: hues, value: y,
                                key: [sat.abs, val.abs, near, blend > 1.1754943508222875e-38 ? blend : 0.0], shrink: f.sub[1].dup)
          nil
        end

        def despill(f, o)
          mix, expand = floats(o, ["mix"], 0.5, 0, 1) + floats(o, ["expand"], 0, 0, 1)
          alpha = Text.switch(o.fetch("alpha", "0")) ? 1 : 0
          planes = rgb_planes(f)
          screen = FFmpeg.choice(o, "type", "green", { "green" => 1, "blue" => 2, "0" => 1, "1" => 2 })
          factor = f32(f32(1.0 - mix) * f32(1.0 - expand))
          scales = floats(o, ["red"], 0, -100, 100) + floats(o, ["green"], -1, -100, 100) + floats(o, ["blue"], 0, -100, 100)
          brightness = floats(o, ["brightness"], 0, -10, 10)[0]
          f.on(planes, "despill", out: planes + (alpha == 1 ? [f.comps.index("a")] : []), screen: screen, mix: mix, factor: factor,
                                  scales: scales, brightness: brightness, alpha: alpha)
          nil
        end
      end

      keyed = %w[color similarity blend]
      hsv_order = %w[hue sat val similarity blend]
      filter("alphaextract", ALPHA, [], &one { |f, o| Keys.alphaextract(f, o) })
      filter("alphamerge", [*ALPHA, "gray"], %w[eof_action shortest repeatlast]) { |fs, o| Keys.alphamerge(fs, o) }
      %w[colorkey colorhold].each { |n| filter(n, RGBA4, keyed, &one { |f, o| Keys.color_key(f, o, n) }) }
      filter("lumakey", YUVA, %w[threshold tolerance softness], &one { |f, o| Keys.lumakey(f, o) })
      filter("hsvkey", YUVA, hsv_order, &one { |f, o| Keys.hsv(f, o, "hsvkey") })
      filter("hsvhold", ["yuv420p", "yuv422p", "yuv444p", *YUVA], hsv_order, &one { |f, o| Keys.hsv(f, o, "hsvhold") })
      filter("despill", RGBA4, %w[type mix expand red green blue brightness alpha], &one { |f, o| Keys.despill(f, o) })
    end
  end
end
