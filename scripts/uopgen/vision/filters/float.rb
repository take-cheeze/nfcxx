# frozen_string_literal: true
# The filters of ffmpeg 6.1.1 on float planar RGB (gbrpf32le) frames, as standard ONNX operators: scripts/vision_ffmpeg_float.py
# in Ruby. scripts/uopgen/targets/host_float.rb makes C of them.
require "fiddle"

module UopGen
  module Vision
    module Float32
      T = FFmpeg::T

      module_function

      def f(x) = Vision.f32(x)

      def exp2f(x)
        @exp2f ||= Fiddle::Function.new(Fiddle.dlopen("libm.so.6")["exp2f"], [Fiddle::TYPE_FLOAT], Fiddle::TYPE_FLOAT)
        @exp2f.call(x)
      end

      # Nodes added to a Frame.
      class Graph
        def initialize(frame) = (@f = frame)

        def op(op, *ins, **attrs)
          out = @f.name!
          @f.nodes << Onnx.node(op, ins, [out], **attrs)
          out
        end

        def const(value, dtype = :float32) = op("Constant", value: Onnx.tensor("", [value], dtype, []))

        def double(v) = op("Cast", v, to: Onnx::DOUBLE)
        def float(v) = op("Cast", v, to: Onnx::FLOAT)

        # FFMAX: a > b ? a : b, so b where one of them is a NaN
        def max(a, b) = op("Where", op("Greater", a, b), a, b)
      end

      def num(o, key, default, lo, hi)
        v = T.number(o.fetch(key, default.to_s))
        raise Error, "#{key} is #{v}, not from #{lo} to #{hi}" unless v >= lo && v <= hi

        v
      end

      def plane(frame, c) = frame.names[frame.comps.index(c)]

      def exposure(frame, args)
        o = T.options("exposure", args, %w[exposure black])
        exposure, black = [["exposure", -3, 3], ["black", -1, 1]].map { |k, lo, hi| f(num(o, k, 0, lo, hi)) }
        diff = f(f(exp2f(-exposure)) - black).abs
        scale = f(1.0 / (diff > 0 ? diff : f(1.0 / 1024)))
        g = Graph.new(frame)
        black = g.const(black)
        scale = g.const(scale)
        frame.names = frame.names.map { |n| g.op("Mul", g.op("Sub", n, black), scale) }
      end

      MIXER = "rgba".chars.product("rgba".chars).map(&:join).freeze

      def colorchannelmixer(frame, args)
        o = T.options("colorchannelmixer", args, [*MIXER, "pc", "pa"])
        raise Error, "pc is not supported" unless %w[none 0].include?(o.fetch("pc", "none")) && num(o, "pa", 0, 0, 1) == 0

        gain = MIXER.to_h { |k| [k, num(o, k, k[0] == k[1] ? 1 : 0, -2, 2).to_f] }
        g = Graph.new(frame)
        planes = "rgb".chars.to_h { |c| [c, g.double(plane(frame, c))] }
        names = frame.names.dup
        "rgb".each_char do |a| # rr*r + rg*g + rb*b in double
          products = "rgb".chars.map { |b| g.op("Mul", g.const(gain[a + b], :float64), planes[b]) }
          names[frame.comps.index(a)] = g.float(g.op("Add", g.op("Add", products[0], products[1]), products[2]))
        end
        frame.names = names
      end

      LEVELS = [["i", "min"], ["i", "max"], ["o", "min"], ["o", "max"]].flat_map { |io, m| "rgba".chars.map { |c| "#{c}#{io}#{m}" } }.freeze

      def colorlevels(frame, args)
        o = T.options("colorlevels", args, [*LEVELS, "preserve"])
        raise Error, "preserve is not supported" unless %w[none 0].include?(o.fetch("preserve", "none"))

        g = Graph.new(frame)
        names = frame.names.dup
        "rgb".each_char do |c|
          imin, imax, omin, omax = [["imin", 0], ["imax", 1], ["omin", 0], ["omax", 1]].map do |k, d|
            f(num(o, c + k, d, k[0] == "i" ? -1 : 0, 1))
          end
          raise Error, "levels that are measured from each frame" if imin < 0 || imax < 0
          raise Error, "#{c}: the input's black and white point are the same" if imin == imax

          coeff = f(f(omax - omin).to_f / f(imax - imin).to_f)
          k = frame.comps.index(c)
          names[k] = g.op("Add", g.op("Mul", g.op("Sub", names[k], g.const(imin)), g.const(coeff)), g.const(omin))
        end
        frame.names = names
      end

      CURVES = { "none" => 0, "linear" => 1, "gamma" => 2, "clip" => 3, "reinhard" => 4, "hable" => 5, "mobius" => 6 }.freeze

      def tonemap(frame, args)
        o = T.options("tonemap", args, %w[tonemap param desat peak])
        text = o.fetch("tonemap", "none")
        name = CURVES.find { |k, v| text == k || text == v.to_s }&.first
        raise Error, "tonemap is #{o['tonemap']}" if name.nil?
        raise Error, "tonemap=gamma needs the maths library's pow" if name == "gamma"

        param = o.key?("param") ? T.number(o["param"]) : Float::NAN
        raise Error, "param is positive" if o.key?("param") && !(param >= 2.2250738585072014e-308)
        if num(o, "desat", 2, 0, Float::INFINITY) > 0 && !frame.matrix.nil?
          raise Error, "desat of frames that have a matrix is not supported: give desat=0"
        end

        peak = num(o, "peak", 0, 0, Float::INFINITY).to_f
        peak = 10.0 if peak == 0 # ff_determine_signal_peak of untagged frames
        if name == "mobius" && param.nan?
          param = f(0.3)
        elsif name == "reinhard" && !param.nan?
          param = (1.0 - param) / param # in double
        end
        param = 1.0 if param.nan?

        g = Graph.new(frame)
        planes = "rgb".chars.to_h { |c| [c, plane(frame, c)] }
        brightest = g.max(g.max(planes["r"], planes["g"]), planes["b"])
        wide = g.double(brightest)
        least = g.const(1e-6, :float64)
        orig = g.float(g.max(wide, least))
        sig = orig
        case name
        when "linear"
          sig = g.float(g.op("Div", g.op("Mul", g.double(sig), g.const(param, :float64)), g.const(peak, :float64)))
        when "clip"
          x = g.float(g.op("Mul", g.double(sig), g.const(param, :float64)))
          zero = g.const(0)
          one = g.const(1)
          x = g.max(x, zero) # maxss, then minss: av_clipf of x86
          sig = g.op("Where", g.op("Less", x, one), x, one)
        when "hable"
          a, b, c, d, e, k = [0.15, 0.50, 0.10, 0.20, 0.02, 0.30].map { |v| f(v) }
          hable = lambda do |x|
            top = g.op("Add", g.op("Mul", x, g.op("Add", g.op("Mul", x, g.const(a)), g.const(f(b * c)))), g.const(f(d * e)))
            bottom = g.op("Add", g.op("Mul", x, g.op("Add", g.op("Mul", x, g.const(a)), g.const(b))), g.const(f(d * k)))
            g.op("Sub", g.op("Div", top, bottom), g.const(f(e / k)))
          end
          mapped = hable.(sig)
          sig = g.op("Div", mapped, hable.(g.const(f(peak))))
        when "reinhard"
          p = g.const(param, :float64)
          s = g.double(sig)
          top = g.op("Mul", g.op("Div", s, g.op("Add", s, p)), g.const(peak + param, :float64))
          sig = g.float(g.op("Div", top, g.const(peak, :float64)))
        when "mobius"
          j = f(param)
          jj = f(j * j)
          two_j = f(2.0 * j)
          a = f(f(-j * j).to_f * (peak - 1.0) / (f(jj - two_j).to_f + peak))
          over = [peak - 1.0, 1e-6].max
          b = f((jj.to_f - two_j.to_f * peak + peak) / over)
          scale = f(f(f(f(b * b) + f(f(2.0 * b) * j)) + jj) / f(b - a))
          mapped = g.op("Div", g.op("Mul", g.const(scale), g.op("Add", sig, g.const(a))), g.op("Add", sig, g.const(b)))
          sig = g.op("Where", g.op("LessOrEqual", sig, g.const(j)), sig, mapped)
        end
        ratio = g.op("Div", sig, orig)
        frame.names = frame.names.map { |n| g.op("Mul", n, ratio) }
      end

      # src * ((factor + offset) * scale); a plane that is not asked for is the factor's (not the source's).
      def multiply(frame, args, factor)
        o = T.options("multiply", args, %w[scale offset planes])
        scale = f(num(o, "scale", 1, 0, 9))
        offset = f(num(o, "offset", 0.5, -1, 1))
        named = o.fetch("planes", "0xF")
        named = { "0xF" => "15", "0xf" => "15" }.fetch(named, named)
        planes = /\A\d+\z/.match?(named) ? named.to_i : -1
        raise Error, "planes is #{o['planes']}" unless planes >= 0 && planes <= 15
        raise Error, "multiply: two videos of one size" unless [factor.fmt, factor.w, factor.h] == [frame.fmt, frame.w, frame.h]

        frame.flush
        factor.flush
        g = Graph.new(frame)
        names = frame.names.dup
        "gbr".chars.each_with_index do |c, p| # ffmpeg's plane p
          k = frame.comps.index(c)
          ref = factor.names[factor.comps.index(c)]
          names[k] = if planes >> p & 1 == 1
                       g.op("Mul", names[k], g.op("Mul", g.op("Add", ref, g.const(offset)), g.const(scale)))
                     else
                       ref
                     end
        end
        frame.names = names
      end
    end

    module FFmpeg
      FLOAT_FILTERS = %w[multiply exposure colorchannelmixer colorlevels tonemap].to_h { |n| [n, Float32.method(n)] }.freeze
    end
  end
end
