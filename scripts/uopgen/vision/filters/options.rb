# frozen_string_literal: true
# What the filters of scripts/vision_ffmpeg_filters.py read their options with.
require_relative "../graph"

module UopGen
  module Vision
    module FFmpeg
      P4 = %w[yuv420p yuv422p yuv444p yuv440p].freeze
      PLANAR = ["gray", "gbrp", *P4].freeze
      RGBS = %w[gbrp rgb24 bgr24].freeze
      ALL = [*PLANAR, "rgb24", "bgr24"].freeze
      RGBA4 = %w[rgba bgra argb abgr].freeze
      YUVA = %w[yuva420p yuva422p yuva444p].freeze
      ALPHA = [*RGBA4, "gbrap", *YUVA].freeze

      module_function

      # An expression's value. never: variables that change from frame to frame.
      def evaluate(name, text, env, never = [])
        e = Text::Expression.new(text, [*env.keys, *never])
        raise Error, "#{name}: '#{text}' depends on the time" unless (e.used & never).empty?

        e.call(env)
      end

      # (int) of a double.
      def whole(v, what)
        raise Error, "#{what} is #{v}" unless v.finite? && v.abs < 2**31

        v.to_i
      end

      def lrint(v, what)
        whole(v, what)
        v.round(half: :even)
      end

      def range_of(o, key, default, lo, hi)
        v = Text.number(o.fetch(key, default.to_s))
        raise Error, "#{key} is #{Kernel.format('%g', v)}, not from #{lo} to #{hi}" unless v >= lo && v <= hi

        v
      end

      def int_option(o, key, default, lo, hi) = range_of(o, key, default, lo, hi).round(half: :even)

      def float_option(o, key, default, lo, hi) = range_of(o, key, default, lo, hi)

      # One of names, a Hash of what may be written to what it is.
      def choice(o, key, default, names)
        v = o.fetch(key, default)
        raise Error, "#{key}=#{v} is not supported (there are #{names.keys.join(', ')})" unless names.key?(v)

        names[v]
      end

      def planes(o, f)
        bits = int_option(o, "planes", 15, 0, 15)
        (0...f.sub.size).select { |p| (bits >> p) & 1 == 1 }
      end

      def alike(fs, size: true)
        a = fs[0]
        fs.drop(1).each do |b|
          raise Error, "the inputs are #{a.fmt} and #{b.fmt}" if b.fmt != a.fmt
          raise Error, "the inputs are #{a.w}x#{a.h} and #{b.w}x#{b.h}" if size && [a.w, a.h] != [b.w, b.h]
        end
      end

      # A table on a plane, unless it changes nothing.
      def table_on(values, f, p)
        t = values.map(&:to_i)
        f.lines[p] << "table #{t.join(' ')}" unless t == (0..255).to_a
      end
    end
  end
end
