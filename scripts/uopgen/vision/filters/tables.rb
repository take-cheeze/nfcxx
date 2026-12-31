# frozen_string_literal: true
# Filters that come to a table for each plane (scripts/vision_ffmpeg_filters.py).
require_relative "options"

module UopGen
  module Vision
    module FFmpeg
      module Tables
        module_function

        # C's division, for b > 0.
        def c_div(a, b) = a >= 0 ? a / b : -(-a / b)

        def eq(f, o)
          never = %w[n r t pos]
          v = [["contrast", "1.0", -1000, 1000], ["brightness", "0.0", -1, 1], ["saturation", "1.0", 0, 3], ["gamma", "1.0", 0.1, 10],
               ["gamma_r", "1.0", 0.1, 10], ["gamma_g", "1.0", 0.1, 10], ["gamma_b", "1.0", 0.1, 10], ["gamma_weight", "1.0", 0, 1]]
              .to_h do |k, d, lo, hi|
            x = Vision.f32(FFmpeg.evaluate("eq", o.fetch(k, d), {}, never))
            [k, Vision.f32([[x, lo].max, hi].min)]
          end
          raise Error, "eval=frame" unless %w[init 0].include?(o.fetch("eval", "init"))

          params = [[v["contrast"], v["brightness"], v["gamma"] * v["gamma_g"]],
                    [v["saturation"], 0.0, Math.sqrt(v["gamma_b"] / v["gamma_g"])],
                    [v["saturation"], 0.0, Math.sqrt(v["gamma_r"] / v["gamma_g"])]]
          f.sub.size.times.zip(params).each do |p, (c, b, g)|
            next if !p || !c || (c == 1 && b == 0 && g == 1)

            if g == 1 && c.abs < 7.9
              k = (c * 256 * 16).to_i
              plus = c_div((100.0 * b + 100.0).to_i * 511, 200) - 128 - c_div(k, 32)
              t = (0..255).map { |x| (((x * k) >> 12) + plus).clamp(0, 255) }
            else
              t = (0..255).map do |i|
                y = c * (i / 255.0 - 0.5) + 0.5 + b
                y = y * (1 - v["gamma_weight"]) + y**(1 / g) * v["gamma_weight"] if y > 0
                y <= 0 ? 0 : y >= 1 ? 255 : (256 * y).to_i
              end
            end
            FFmpeg.table_on(t, f, p)
          end
          nil
        end
      end

      filter("eq", %w[gray yuv420p yuv422p yuv444p],
             %w[contrast brightness saturation gamma gamma_r gamma_g gamma_b gamma_weight eval],
             &one { |f, o| Tables.eq(f, o) })
    end
  end
end
