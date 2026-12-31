# frozen_string_literal: true
# Filters of several inputs: xstack, overlay, blend, lut2, the masked ones, xmedian, mix, limitdiff, framepack, premultiply
# (scripts/vision_filters.py and the options of scripts/vision_ffmpeg_filters.py).
require_relative "options"
require_relative "places"

module UopGen
  module Vision
    module Ops
      module_function

      BLEND = %w[normal addition subtract average darken lighten difference multiply screen].freeze

      def distance(g, a, b)
        d = g.sub(g.max(a, b), g.min(a, b))
        d.lo = [d.lo, 0].max
        d.hi = [d.hi, 255].min
        d
      end

      # Images whose pixels are sorted, of which only those numbered `want` are made.
      def sorted(g, v, want)
        v = v.dup
        n = v.size
        steps = (0...n).flat_map { |i| (i % 2).step(n - 2, 2).map { |j| [j, j + 1] } }
        if n == 8
          steps = [[0, 1], [2, 3], [4, 5], [6, 7], [0, 2], [1, 3], [4, 6], [5, 7], [1, 2], [5, 6], [0, 4], [1, 5], [2, 6], [3, 7],
                   [2, 4], [3, 5], [1, 2], [3, 4], [5, 6]]
        end
        need = want.to_set
        todo = []
        steps.reverse_each do |i, j|
          next unless need.include?(i) || need.include?(j)

          todo << [i, j, need.include?(i), need.include?(j)]
          need |= [i, j]
        end
        todo.reverse_each do |i, j, low, high|
          v[i], v[j] = (low ? g.min(v[i], v[j]) : nil), (high ? g.max(v[i], v[j]) : nil)
        end
        want.map { |i| v[i] }
      end

      Nodes.written("xmedian", %w[index]) do |g, planes, a|
        i = a["index"]
        next Ops.sorted(g, planes, [i]) if planes.size.odd?

        [g.shr(g.add(*Ops.sorted(g, planes, [i - 1, i])), 1)]
      end

      Nodes.written("mean") { |g, planes, _a| [g.div(g.sum(planes.map { |v| [v, 1] }, planes.size / 2), planes.size)] }

      Nodes.written("mix", %w[weights scale]) do |g, planes, a|
        s = nil
        planes.zip(a["weights"]).each do |v, k|
          t = g.real(v) * Vision.f32(k)
          s = s.nil? ? t : s + t
        end
        [(s * a["scale"]).nearest]
      end

      # filtered, source, reference.
      Nodes.written("limitdiff", %w[thresholds]) do |g, planes, a|
        v, old, ref = planes
        lo, hi = a["thresholds"]
        d = Ops.distance(g, v, ref)
        r = old
        if hi > lo + 1
          size = g.div(g.mul(Ops.distance(g, v, old), g.clamp(g.add(g.mul(d, -1), hi), 0, hi)), hi - lo)
          r = g.where("Greater", v, old, g.clamp(g.add(old, size)), g.clamp(g.sub(old, size)))
          r = g.where("Greater", d, hi - 1, old, r)
        end
        [g.where("Greater", d, lo, r, v)]
      end

      Nodes.written("maskedclamp", %w[undershoot overshoot]) do |g, planes, a|
        v, dark, bright = planes
        [g.min(g.max(v, g.add(dark, -a["undershoot"])), g.add(bright, a["overshoot"]))]
      end

      # top and bottom. opacity is of the modes that have no table.
      Nodes.written("blend", %w[mode opacity]) do |g, planes, a|
        t, b = planes
        if a["mode"] == "normal"
          k = Vision.f32(a["opacity"])
          next [(g.real(t) * k + g.real(b) * Vision.f32(1.0 - k)).byte]
        end
        both = {
          "addition" => -> { g.clamp(g.add(t, b)) }, "subtract" => -> { g.clamp(g.sub(t, b)) },
          "average" => -> { g.shr(g.add(t, b), 1) }, "darken" => -> { g.min(t, b) }, "lighten" => -> { g.max(t, b) },
          "difference" => -> { Ops.distance(g, t, b) }, "multiply" => -> { g.div(g.mul(t, b), 255) },
          "screen" => -> { Ops.negative(g, g.div(g.mul(Ops.negative(g, t), Ops.negative(g, b)), 255)) }
        }
        raise Error, "blend: no formula for #{a['mode']} (its table is lut2)" unless both.key?(a["mode"])

        [both[a["mode"]].call]
      end

      %w[min max].each do |kind|
        Nodes.written("masked#{kind}") do |g, planes, _a|
          v, x, y = planes
          dx = Ops.distance(g, v, x)
          dy = Ops.distance(g, v, y)
          [kind == "min" ? g.where("Greater", dx, dy, y, x) : g.where("Greater", dy, dx, y, x)]
        end
      end

      Nodes.written("maskedthreshold", %w[threshold mode]) do |g, planes, a|
        v, ref = planes
        next [g.where("Greater", Ops.distance(g, v, ref), a["threshold"], ref, v)] if a["mode"] == "abs"

        [g.where("Greater", g.sub(ref, v), a["threshold"], v, g.clamp(g.add(ref, -a["threshold"])))]
      end

      Nodes.written("maskedmerge") do |g, planes, _a|
        b, o, m = planes
        s = g.add(g.add(g.mul(b, Ops.negative(g, m)), g.mul(o, m)), 127)
        [g.clamp(g.div(s, 255))]
      end

      Nodes.written("threshold") do |g, planes, _a|
        v, t, lo, hi = planes
        [g.where("Greater", v, t, hi, lo)]
      end
    end

    module FFmpeg
      module Several
        module_function

        def both(fs, name, p, **attrs) = fs[0].on([p], name, others: fs.drop(1), **attrs)

        def heat(a, b) = a == 0 ? 0 : 255 - [(255 - b) * (255 - b) / [a, 1].max, 255].min
        def burn(a, b) = a == 0 ? a : [0, 255 - ((255 - b) << 8) / [a, 1].max].max
        def dodge(a, b) = a == 255 ? a : [255, (b << 8) / [255 - a, 1].max].min
        def reflect(a, b) = b == 255 ? b : [255, a * a / [255 - b, 1].max].min
        def f32(x) = Vision.f32(x)

        BLENDS = {
          "grainmerge" => ->(a, b) { (a + b - 128).clamp(0, 255) }, "grainextract" => ->(a, b) { (128 + a - b).clamp(0, 255) },
          "multiply128" => ->(a, b) { Several.f32(Several.f32(Several.f32((a - 128) * b) / 32.0) + 128.0).truncate.clamp(0, 255) },
          "negation" => ->(a, b) { 255 - (255 - a - b).abs }, "extremity" => ->(a, b) { (255 - a - b).abs },
          "overlay" => ->(a, b) { a < 128 ? 2 * (a * b / 255) : 255 - 2 * ((255 - a) * (255 - b) / 255) },
          "hardlight" => ->(a, b) { b < 128 ? 2 * (a * b / 255) : 255 - 2 * ((255 - a) * (255 - b) / 255) },
          "hardmix" => ->(a, b) { a < 255 - b ? 0 : 255 }, "heat" => ->(a, b) { Several.heat(a, b) },
          "freeze" => ->(a, b) { Several.heat(b, a) },
          "divide" => ->(a, b) { b == 0 ? 255 : [255 * a / [b, 1].max, 255].min }, "dodge" => ->(a, b) { Several.dodge(a, b) },
          "burn" => ->(a, b) { Several.burn(a, b) },
          "softlight" => ->(a, b) { (a * a / 255 + 2 * (b * (a * (255 - a) / 255) / 255)).clamp(0, 255) },
          "exclusion" => ->(a, b) { a + b - 2 * a * b / 255 },
          "pinlight" => ->(a, b) { b < 128 ? [a, 2 * b].min : [a, 2 * (b - 128)].max },
          "phoenix" => ->(a, b) { [a, b].min - [a, b].max + 255 },
          "reflect" => ->(a, b) { Several.reflect(a, b) }, "glow" => ->(a, b) { Several.reflect(b, a) },
          "and" => ->(a, b) { a & b }, "or" => ->(a, b) { a | b }, "xor" => ->(a, b) { a ^ b },
          "vividlight" => ->(a, b) { a < 128 ? Several.burn(2 * a, b) : Several.dodge(2 * (a - 128), b) },
          "linearlight" => ->(a, b) { (b < 128 ? b + 2 * a - 255 : b + 2 * (a - 128)).clamp(0, 255) },
          "softdifference" => lambda do |a, b|
            v = if a > b
                  b == 255 ? 0 : (a - b) * 255 / [255 - b, 1].max
                else
                  b == 0 ? 0 : (b - a) * 255 / [b, 1].max
                end
            v.clamp(0, 255)
          end,
          "geometric" => ->(a, b) { Several.f32(Math.sqrt(Several.f32(a * b))).round(half: :even) },
          "harmonic" => ->(a, b) { 2 * a * b / [a + b, 1].max },
          "bleach" => ->(a, b) { 255 - a - b }, "stain" => ->(a, b) { 510 - a - b },
          "hardoverlay" => lambda do |a, b|
            next 255 if a == 255

            [255, 255 * b / [510 - 2 * a, 1].max * (a > 128 ? 1 : 0) + 2 * a * b / 255 * (a <= 128 ? 1 : 0)].min
          end,
          "addition" => ->(a, b) { [255, a + b].min }, "subtract" => ->(a, b) { [0, a - b].max },
          "average" => ->(a, b) { (a + b) / 2 }, "darken" => ->(a, b) { [a, b].min }, "lighten" => ->(a, b) { [a, b].max },
          "difference" => ->(a, b) { (a - b).abs }, "multiply" => ->(a, b) { a * b / 255 },
          "screen" => ->(a, b) { 255 - (255 - a) * (255 - b) / 255 }
        }.freeze
        MODES = { "addition128" => "grainmerge", "difference128" => "grainextract" }
                .merge([*BLENDS.keys, "normal"].to_h { |n| [n, n] }).freeze

        # A table of lut2 from an expression of the two pixels; the index is x + 256 * y.
        def pair_table(name, text, names, env, never)
          e = Text::Expression.new(text, [*names, *env.keys, *never])
          raise Error, "'#{text}' depends on the place or the time" unless (e.used & never).empty?

          env = env.dup
          top = name == "blend" ? 256 : 65_536
          Array.new(65_536) do |i|
            x = i & 255
            y = i >> 8
            names.each_with_index { |n, k| env[n] = (k.even? ? x : y).to_f }
            v = e.call(env)
            raise Error, "'#{text}' of #{x} and #{y} is #{Kernel.format('%g', v)}" if v.nan? || !(v > -1 && v < top)

            [v.to_i, 255].min
          end
        end

        def xstack(fs, o)
          FFmpeg.alike(fs, size: false)
          at = []
          if o.key?("grid") || !o.key?("layout")
            raise Error, "one of grid and layout" if o.key?("layout") || (!o.key?("grid") && fs.size != 2)

            cols, rows = xgrid(o.fetch("grid", "2x1"))
            y = 0
            rows.times do |r|
              row = fs[r * cols, cols] || []
              x = 0
              if row.any? { |g| g.h != row[0].h } || row.sum(&:w) != fs.first(cols).sum(&:w)
                raise Error, "inputs that make no grid"
              end

              row.each do |g|
                at << [x, y]
                x += g.w
              end
              y += row[0].h
            end
          else
            parts = o["layout"].split("|", -1)
            raise Error, "a layout for #{parts.size} inputs" if parts.size != fs.size

            parts.each_with_index do |part, i|
              raise Error, "the layout #{part}" unless /\A([wh]?\d+\+)*[wh]?\d+_([wh]?\d+\+)*[wh]?\d+\z/.match?(part)

              at << part.split("_").map do |side|
                side.split("+").sum do |t|
                  k = "wh".include?(t[0]) ? t[1..].to_i : -1
                  raise Error, "the layout #{part}" if k == i || k >= fs.size

                  t[0] == "w" ? fs[k].w : t[0] == "h" ? fs[k].h : t.to_i
                end
              end
            end
          end
          w = at.zip(fs).map { |(x, _), g| x + g.w }.max
          h = at.zip(fs).map { |(_, y), g| y + g.h }.max
          seen = Array.new(h) { "\0".b * w }
          at.zip(fs).each { |(x, y), g| (y...(y + g.h)).each { |r| seen[r][x, g.w] = "\x01".b * g.w } }
          text = o.fetch("fill", "none")
          raise Error, "pixels that no input covers, without fill" if text == "none" && seen.any? { |r| r.include?("\0") }

          f = fs[0]
          c = text == "none" ? [0] * 3 : Places.fill(f, Text.colour(text))
          sw, sh = f.sub[-1]
          if at.zip(fs).any? { |(x, y), _| x % (1 << sw) != 0 || y % (1 << sh) != 0 }
            raise Error, "odd positions"
          end

          f.sub.each_with_index do |(a, b), p|
            f.on([p], "pad", x: at[0][0] >> a, y: at[0][1] >> b, width: -(-w >> a), height: -(-h >> b), value: c[p])
          end
          f.w = w
          f.h = h
          at.drop(1).zip(fs.drop(1)).each do |(x, y), g|
            f.sub.each_with_index { |(a, b), p| both([f, g], "overlay", p, x: x >> a, y: y >> b) }
          end
          f
        end

        def xgrid(text)
          m = /\A(\d+)x(\d+)\z/.match(text)
          raise Error, "xstack: the grid #{text}" unless m && m[1].to_i * m[2].to_i != 0

          [m[1].to_i, m[2].to_i]
        end

        # An overlay with alpha is blended as vf_overlay.c blends it on a main image without; of one without alpha, which
        # ffmpeg gives one that is opaque, the pixels replace the main image's.
        def overlay(fs, o)
          f, g = fs
          wants = { "yuv420" => "yuv420p", "yuv422" => "yuv422p", "yuv444" => "yuv444p", "gbrp" => "gbrp" }
          want = o.fetch("format", "yuv420")
          packed = want == "rgb" && %w[rgb24 bgr24].include?(f.fmt)
          raise Error, "format=#{want} would convert #{f.fmt}" if !packed && (!wants.key?(want) || wants[want] != f.fmt)

          alpha = packed ? RGBA4 : [f.fmt == "gbrp" ? "gbrap" : "yuva#{f.fmt[3..]}"]
          raise Error, "the inputs are #{f.fmt} and #{g.fmt}" unless [f.fmt, *alpha].include?(g.fmt)

          premultiplied = { "straight" => false, "0" => false, "premultiplied" => true, "1" => true }[o.fetch("alpha", "straight")]
          raise Error, "alpha=#{o['alpha']}" if premultiplied.nil?

          sw, sh = f.sub[-1]
          env = { "main_w" => f.w, "W" => f.w, "main_h" => f.h, "H" => f.h, "overlay_w" => g.w, "w" => g.w, "overlay_h" => g.h,
                  "h" => g.h, "hsub" => 1 << sw, "vsub" => 1 << sh }.transform_values(&:to_f)
          env["x"] = env["y"] = Float::NAN
          %w[x y x].each { |k| env[k] = FFmpeg.evaluate("overlay", o.fetch(k, "0"), env, %w[n t pos]) }
          x = FFmpeg.whole(env["x"], "x") >> sw << sw
          y = FFmpeg.whole(env["y"], "y") >> sh << sh
          fs.each(&:flush)
          f.sub.each_with_index do |(a, b), p|
            if g.fmt == f.fmt
              both(fs, "overlay", p, x: x >> a, y: y >> b)
            else
              out = f.name!
              q, qa = packed ? [g.comps.index(f.comps[p]), g.comps.index("a")] : [p, 3]
              kind = packed ? 3 : p != 0 && f.fmt != "gbrp" ? 2 : 1
              f.node!("alphaover", [f.names[p], g.names[q], g.names[qa]], [out], x: x >> a, y: y >> b, sub: [b, a],
                                                                             premultiplied: kind * (premultiplied ? 1 : 0))
              f.names[p] = out
            end
          end
          f
        end

        def blend(fs, o)
          FFmpeg.alike(fs)
          f = fs[0]
          whole = FFmpeg.float_option(o, "all_opacity", 1, 0, 1)
          f.sub.size.times do |p|
            mode = FFmpeg.choice(o, o.key?("all_mode") ? "all_mode" : "c#{p}_mode", "normal", MODES)
            k = whole < 1 ? whole : FFmpeg.float_option(o, "c#{p}_opacity", 1, 0, 1)
            text = o.fetch("c#{p}_expr") { o["all_expr"] }
            if !text.nil?
              h, w = f.size(p)
              env = { "W" => w.to_f, "H" => h.to_f, "SW" => w.to_f / f.w, "SH" => h.to_f / f.h }
              both(fs, "lut2", p, table: pair_table("blend", text, %w[A B TOP BOTTOM], env, %w[X Y T N]))
            elsif (k == 0 && mode != "normal") || (mode == "normal" && k == 1)
              next # the first input
            elsif mode == "normal" || (Ops::BLEND.include?(mode) && k == 1)
              both(fs, "blend", p, mode: mode, opacity: Vision.f32(k))
            else
              fn = BLENDS.fetch(mode)
              table = Array.new(65_536) do |i|
                a = i & 255
                b = i >> 8
                v = fn.call(a, b)
                v = f32(f32(a) + f32(f32(v - a) * f32(k))).truncate if k < 1 || %w[bleach stain].include?(mode)
                raise Error, "#{mode} leaves 0..255, and what then happens depends on the compiler" if v < 0 || v > 255

                v.to_i
              end
              both(fs, "lut2", p, table: table)
            end
          end
          f
        end

        def lut2(fs, o)
          FFmpeg.alike(fs)
          f = fs[0]
          raise Error, "more than 8 bits" unless [0, 8].include?(FFmpeg.int_option(o, "d", 0, 0, 16))

          f.sub.size.times do |p|
            text = o.fetch("c#{p}", "x")
            next if text == "x"

            env = { "w" => f.w.to_f, "h" => f.h.to_f, "bdx" => 8.0, "bdy" => 8.0 }
            both(fs, "lut2", p, table: pair_table("lut2", text, %w[x y], env, []))
          end
          f
        end

        def masked(fs, o, name)
          FFmpeg.alike(fs)
          attrs = {}
          if name == "maskedthreshold"
            attrs = { threshold: [FFmpeg.int_option(o, "threshold", 1, 0, 65_535), 255].min,
                      mode: FFmpeg.choice(o, "mode", "abs", { "abs" => "abs", "diff" => "diff", "0" => "abs", "1" => "diff" }) }
          end
          fs[0].sub.size.times do |p|
            if FFmpeg.planes(o, fs[0]).include?(p)
              both(fs, name, p, **attrs)
            elsif name == "maskedthreshold" # a plane that is not named is that of the second input
              fs.each(&:flush)
              fs[0].names[p] = fs[1].names[p]
            end
          end
          fs[0]
        end

        def xmedian(fs, o)
          FFmpeg.alike(fs)
          n = fs.size
          raise Error, "#{n} inputs" if n > 16

          i = Vision.f32(Vision.f32(Vision.f32(n / 2) * 2.0) * Vision.f32(FFmpeg.float_option(o, "percentile", 0.5, 0, 1))).to_i
          f = fs[n / 2] # whose other planes stay
          fs.each(&:flush)
          f.sub.size.times do |p|
            next unless FFmpeg.planes(o, f).include?(p)

            both([f, *fs.reject { |g| g.equal?(f) }], "xmedian", p, index: n.odd? ? i : [[i, 1].max, n - 1].min)
          end
          f
        end

        # over_time: as tmix, which answers the rounded mean if all weights are the same.
        def mix(fs, o, over_time = false)
          FFmpeg.alike(fs)
          text = o.fetch("weights", "1 1").gsub(/\A[ |]+|[ |]+\z/, "").split(/[ |]+/, -1).map { |t| f32(Text.number(t)) }.first(fs.size)
          weights = text + [text[-1]] * (fs.size - text.size)
          total = weights.reduce(0.0) { |s, w| f32(s + w) }
          scale = f32(FFmpeg.float_option(o, "scale", 0, 0, 32_767))
          mean = over_time && weights.uniq.size == 1 && total != 0 && (scale == 0 || scale == f32(1.0 / total))
          raise Error, "weights that sum to 0" if scale == 0 && total == 0

          scale = f32(1.0 / total) if scale == 0
          bits = FFmpeg.int_option(o, "planes", 15, 0, 15)
          fs[0].sub.size.times do |p|
            next unless (bits >> (%w[rgb24 bgr24].include?(fs[0].fmt) ? 0 : p)) & 1 == 1

            mean ? both(fs, "mean", p) : both(fs, "mix", p, weights: weights, scale: scale)
          end
          fs[0]
        end

        def limitdiff(fs, o)
          FFmpeg.alike(fs)
          lo = f32(f32(FFmpeg.float_option(o, "threshold", f32(1.0 / 255), 0, 1)) * 255.0).to_i
          hi = f32(f32(lo) * f32(FFmpeg.float_option(o, "elasticity", 2, 0, 10))).to_i
          FFmpeg.planes(o, fs[0]).each { |p| fs[0].on([p], "limitdiff", others: [fs[1], fs[-1]], thresholds: [lo, hi]) }
          fs[0]
        end

        def maskedclamp(fs, o)
          FFmpeg.alike(fs)
          under, over = %w[undershoot overshoot].map { |k| FFmpeg.int_option(o, k, 0, 0, 65_535) }
          raise Error, "more than 255, and what then happens depends on the processor" if [under, over].max > 255

          FFmpeg.planes(o, fs[0]).each { |p| both(fs, "maskedclamp", p, undershoot: under, overshoot: over) }
          fs[0]
        end

        def framepack(fs, o)
          FFmpeg.alike(fs)
          f = fs[0]
          names = { "sbs" => "sbs", "tab" => "tab", "lines" => "lines", "columns" => "columns", "1" => "sbs", "2" => "tab" }
          how = FFmpeg.choice(o, "format", "sbs", names)
          axis = %w[tab lines].include?(how) ? 2 : 3
          odd = axis == 2 ? f.h % (1 << f.sub[-1][1]) : f.w % (1 << f.sub[-1][0])
          raise Error, "an odd size" if odd != 0

          f.sub.size.times do |p|
            if %w[sbs tab].include?(how)
              both(fs, axis == 3 ? "hstack" : "vstack", p)
            else
              both(fs, "interleave", p, axis: axis, mean: how == "columns" && p > 0 && f.sub[p] != [0, 0] ? 1 : 0)
            end
          end
          axis == 2 ? f.h *= 2 : f.w *= 2
          f
        end

        def c_div(a, b)
          b = [b, 1].max
          a < 0 ? -(-a / b) : a / b
        end

        def premultiply(fs, o, inverse)
          FFmpeg.alike(fs)
          raise Error, "inplace needs alpha" if Text.switch(o.fetch("inplace", "0"))

          f, alpha = fs
          alpha.flush
          alpha.names = [alpha.names[0]] * alpha.names.size
          FFmpeg.planes(o, f).each do |p|
            table = Array.new(65_536) do |i|
              v = i & 255
              a = i >> 8
              times = a + (a >> 1 & 1)
              t = if f.fmt == "yuv444p" && p != 0
                    inverse ? 128 + c_div((v - 128) * 255, a) : (((v - 128) * times) >> 8) + 128
                  else
                    c = (f.fmt == "yuv444p" ? !f.full : !f.full.nil? && !f.full) ? 16 : 0
                    inverse ? [v - c, 0].max * 255 / [a, 1].max + c : (((v - c) * times + 128) >> 8) + c
                  end
              t = a > 0 && a < 255 ? [t, 255].min & 255 : v if inverse # what is below 0 wraps
              t
            end
            both([f, alpha], "lut2", p, table: table)
          end
          f
        end
      end

      filter("xmedian", PLANAR, %w[inputs planes percentile eof_action shortest repeatlast]) { |fs, o| Several.xmedian(fs, o) }
      filter("mix", ALL, %w[inputs weights scale planes duration]) { |fs, o| Several.mix(fs, o) }
      filter("limitdiff", PLANAR, %w[threshold elasticity reference planes eof_action shortest repeatlast]) { |fs, o| Several.limitdiff(fs, o) }
      filter("maskedclamp", PLANAR, %w[undershoot overshoot planes]) { |fs, o| Several.maskedclamp(fs, o) }
      filter("framepack", PLANAR, %w[format]) { |fs, o| Several.framepack(fs, o) }
      filter("xstack", ALL, %w[inputs layout grid shortest fill]) { |fs, o| Several.xstack(fs, o) }
      filter("overlay", [*ALL, *YUVA, "gbrap", *RGBA4], %w[x y eof_action eval shortest format repeatlast alpha]) { |fs, o| Several.overlay(fs, o) }
      filter("blend", PLANAR, [*(0..3).map { |i| "c#{i}_mode" }, "all_mode", *(0..3).map { |i| "c#{i}_expr" }, "all_expr",
                               *(0..3).map { |i| "c#{i}_opacity" }, "all_opacity", "eof_action", "shortest", "repeatlast"]) { |fs, o| Several.blend(fs, o) }
      filter("lut2", PLANAR, %w[c0 c1 c2 c3 d eof_action shortest repeatlast]) { |fs, o| Several.lut2(fs, o) }
      %w[maskedmin maskedmax maskedmerge maskedthreshold threshold].each do |name|
        order = name == "maskedthreshold" ? %w[threshold planes mode] : %w[planes]
        filter(name, PLANAR, order) { |fs, o| Several.masked(fs, o, name) }
      end
      filter("premultiply", %w[gray yuv420p yuv422p yuv444p gbrp], %w[planes inplace]) { |fs, o| Several.premultiply(fs, o, false) }
      filter("unpremultiply", %w[gray yuv420p yuv422p yuv444p gbrp], %w[planes inplace]) { |fs, o| Several.premultiply(fs, o, true) }
    end
  end
end
