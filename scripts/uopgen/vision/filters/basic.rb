# frozen_string_literal: true
# The filters that scripts/vision_ffmpeg.py has itself: tables, flips, crop, convolution.
require_relative "../graph"

module UopGen
  module Vision
    module FFmpeg
      module Basic
        T = Text
        module_function

        def planar(f, name)
          raise Error, "#{name} would convert #{f.fmt}" if PACKED.include?(f.fmt)
        end

        def negate(f, args, _)
          o = T.options("negate", args, %w[components negate_alpha])
          comps = f.fmt == "gray" ? "y" : f.comps
          raise Error, "negate would convert #{f.fmt}" if comps.include?("x")

          if o.key?("components")
            planar(f, "negate of some components") if %w[rgb24 bgr24].include?(f.fmt)
            names = o["components"].split("+", -1)
            unless names.all? { |n| n.length == 1 && comps.include?(n) }
              raise Error, "negate: the components #{o['components']} of #{f.fmt}"
            end
          else
            names = T.switch(o.fetch("negate_alpha", "0")) && !PACKED.include?(f.fmt) ? comps : comps.delete("a") # as ffmpeg does it
            names = names.chars
          end
          names.map { |n| comps.index(n) }.uniq.sort.each { |p| f.lines[p] << "negate" }
        end

        def lut(f, args, _)
          o = T.options("lut", args, %w[c0/y/r c1/u/g c2/v/b c3/a])
          level = ->(e) { (e["clipval"] - e["minval"]) / (e["maxval"] - e["minval"]) }
          scaled = ->(e, v) { v * (e["maxval"] - e["minval"]) + e["minval"] }
          bt709 = lambda do |e, g|
            v = level.(e)
            scaled.(e, v < 0.018 ? 4.5 * v : 1.099 * T.pow(v, 1.0 / g) - 0.099)
          end
          raise Error, "lut would convert #{f.fmt}" if f.comps.include?("x")

          funcs = { "gammaval" => ->(e, g) { scaled.(e, T.pow(level.(e), g)) }, "gammaval709" => bt709 }
          f.lines.size.times do |p|
            comp = RGB.include?(f.fmt) ? "rgba".index(f.comps[p]) : p
            text = o.fetch("c#{comp}", "clipval")
            e = T::Expression.new(text, %w[w h val maxval minval negval clipval], funcs: funcs)
            lo, hi = f.limited && comp < 3 ? [16, p != 0 ? 240 : 235] : [0, 255]
            t = (0..255).map do |v|
              r = e.call({ "w" => f.w.to_f, "h" => f.h.to_f, "val" => v.to_f, "maxval" => hi.to_f, "minval" => lo.to_f,
                           "negval" => [[lo + hi - v, lo].max, hi].min.to_f, "clipval" => [[v, lo].max, hi].min.to_f })
              FFmpeg.integer(r, "lut: '#{text}' of #{v}").to_i.clamp(0, 255)
            end
            f.lines[p] << FFmpeg.table(t) unless t == (0..255).to_a
          end
        end

        def limiter(f, args, _)
          planar(f, "limiter")
          o = T.options("limiter", args, %w[min max planes])
          lo, hi, planes = [%w[min 0], %w[max 65535], %w[planes 15]].map { |k, d| T.number(o.fetch(k, d)).to_i }
          lo, hi = [lo, 255].min, [hi, 255].min
          raise Error, "limiter: min is more than max" if lo > hi

          f.lines.each_with_index do |own, p|
            own << FFmpeg.table((0..255).map { |v| [[v, lo].max, hi].min }) if (planes >> p) & 1 == 1
          end
        end

        def plain(*lines)
          lambda do |f, args, _|
            raise Error, "an option for a filter that has none" unless args.empty?

            f.all(*lines)
          end
        end

        # realtime and cue: they hold frames back and hand them on as they are.
        def waits(name, order) = ->(_f, args, _) { T.options(name, args, order) }

        def transpose(f, args, _)
          names = { "cclock_flip" => 0, "clock" => 1, "cclock" => 2, "clock_flip" => 3 }
          o = T.options("transpose", args, %w[dir passthrough], names)
          d = T.number(o.fetch("dir", 0).to_s).to_i
          raise Error, "transpose: passthrough is not supported" unless %w[none 0].include?(o.fetch("passthrough", "none")) && (0..3).cover?(d)
          raise Error, "transpose would convert #{f.fmt}" if f.sub.any? { |a, b| a != b }

          f.all("transpose", *[[], ["hflip"], ["vflip"], %w[hflip vflip]][d])
          f.w, f.h = f.h, f.w
        end

        def crop(f, args, _)
          o = T.options("crop", args, %w[w/out_w h/out_h x y keep_aspect exact])
          sw, sh = f.sub.map(&:first).max, f.sub.map(&:last).max
          env = %w[x y out_w ow out_h oh t].to_h { |k| [k, Float::NAN] }
          env.merge!("in_w" => f.w.to_f, "iw" => f.w.to_f, "in_h" => f.h.to_f, "ih" => f.h.to_f, "a" => Vision.f32(f.w) / f.h,
                     "hsub" => (1 << sw).to_f, "vsub" => (1 << sh).to_f, "n" => 0.0)
          e = [%w[w iw], %w[h ih], ["x", "(in_w-out_w)/2"], ["y", "(in_h-out_h)/2"]]
              .to_h { |k, d| [k, T::Expression.new(o.fetch(k, d), env.keys)] }
          if e.values.any? { |x| !(x.used & %w[n t]).empty? } || !(e["w"].used & %w[x y]).empty? || !(e["h"].used & %w[x y]).empty?
            raise Error, "crop: a position that depends on time, or a size that depends on the position"
          end

          let = lambda do |names, x|
            v = x.call(env)
            names.each { |n| env[n] = v }
            v
          end
          lrint = ->(v, what) { FFmpeg.integer(v, "crop: #{what}").round(half: :even) }
          let.(%w[out_w ow], e["w"])
          h = lrint.(let.(%w[out_h oh], e["h"]), "h")
          w = lrint.(let.(%w[out_w ow], e["w"]), "w")
          exact = %w[1 true yes on enable enabled].include?(o.fetch("exact", "0"))
          even = ->(v, s) { exact ? v : v & ~((1 << s) - 1) }
          w, h = even.(w, sw), even.(h, sh)
          raise Error, "crop: #{w}x#{h} of #{f.w}x#{f.h}" unless w > 0 && w <= f.w && h > 0 && h <= f.h

          let.(["x"], e["x"])
          y = lrint.(let.(["y"], e["y"]), "y")
          x = lrint.(let.(["x"], e["x"]), "x")
          x, y = even.([[x, 0].max, f.w - w].min, sw), even.([[y, 0].max, f.h - h].min, sh)
          f.lines.zip(f.sub) { |own, (a, b)| own << "crop #{y >> b} #{x >> a} #{-(-h >> b)} #{-(-w >> a)}" }
          f.w, f.h = w, h
        end

        def convolution(f, args, like)
          planar(f, "convolution")
          o = T.options("convolution", args, %w[m rdiv bias mode].flat_map { |k| (0..3).map { |p| "#{p}#{k}" } })
          border, reads_rdiv = like[0, 2]
          f.lines.each_with_index do |own, p|
            text = o.fetch("#{p}m", "0 0 0 0 1 0 0 0 0")
            raise Error, "convolution: only square matrices" unless %w[square 0].include?(o.fetch("#{p}mode", "square"))
            raise Error, "convolution: the matrix '#{text}'" unless /\A\s*[-+]?\d+([ |]+[-+]?\d+)*\s*\z/.match?(text)

            m = text.strip.split(/[ |]+/).map { |v| Integer(v.delete_prefix("+"), 10) }
            raise Error, "convolution: a matrix of #{m.size} numbers" unless [9, 25, 49].include?(m.size)

            rdiv = reads_rdiv ? Vision.f32(T.number(o.fetch("#{p}rdiv", "0"))) : 0
            rdiv = Vision.f32(1.0 / (m.sum == 0 ? 1 : m.sum)) if rdiv == 0
            bias = Vision.f32(T.number(o.fetch("#{p}bias", "0")))
            next if m.sum(&:abs) == 1 && m[m.size / 2] == 1 && rdiv == 1 && bias == 0
            raise Error, "convolution: a matrix with a negative sum" if rdiv <= 0

            own << Nodes.filter_of(Nodes.custom_node(FF, "convolution", "x", "y", matrix: m, rdiv: rdiv, bias: bias, border: border))
          end
        end

        { "negate" => method(:negate), "lut" => method(:lut), "lutyuv" => method(:lut), "lutrgb" => method(:lut),
          "limiter" => method(:limiter), "hflip" => plain("hflip"), "vflip" => plain("vflip"), "transpose" => method(:transpose),
          "crop" => method(:crop), "convolution" => method(:convolution), "null" => plain, "copy" => plain,
          "pixdesctest" => plain, "realtime" => waits("realtime", %w[limit speed]),
          "cue" => waits("cue", %w[cue preroll buffer]) }.each { |name, run| FFmpeg::BASIC[name] = run }
      end
    end
  end
end
