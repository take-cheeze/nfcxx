# frozen_string_literal: true
# setsar, setdar, setfield, setrange, setparams: what is said of the frames (scripts/vision_ffmpeg_filters.py).
require_relative "options"

module UopGen
  module Vision
    module FFmpeg
      module Marks
        module_function

        RANGE = { "auto" => nil, "-1" => nil, "limited" => 0, "tv" => 0, "mpeg" => 0, "1" => 0, "full" => 1, "pc" => 1, "jpeg" => 1,
                  "2" => 1 }.freeze
        SPACE = { "auto" => nil, "-1" => nil, "bt709" => "bt709", "fcc" => "fcc", "bt470bg" => "bt601", "smpte170m" => "bt601",
                  "smpte240m" => "smpte240m", "bt2020nc" => "bt2020" }.freeze
        FIELD = { "auto" => nil, "-1" => nil, "bff" => "bff", "0" => "bff", "tff" => "tff", "1" => "tff", "prog" => "", "2" => "" }.freeze

        def setrange(f, o)
          v = FFmpeg.choice(o, "range", "auto", RANGE)
          unless v.nil?
            raise Error, "the range of #{f.fmt}" unless P4.include?(f.fmt)

            f.full = v == 1
          end
          nil
        end

        def setfield(f, o, key)
          v = FFmpeg.choice(o, key, "auto", FIELD)
          f.field = v.empty? ? nil : v unless v.nil?
          nil
        end

        def setparams(f, o)
          setrange(f, o)
          setfield(f, o, "field_mode")
          v = FFmpeg.choice(o, "colorspace", "auto", SPACE)
          f.matrix = v unless v.nil?
          nil
        end

        # The shape of the pixels, which only `delogo` asks for.
        def shape(f, o)
          f.square = o == { "sar" => "1" } || o == { "sar" => "1/1" }
          nil
        end
      end

      filter("setsar", [*ALL, *ALPHA], %w[sar/ratio/r max], &one { |f, o| Marks.shape(f, o) })
      filter("setdar", [*ALL, *ALPHA], %w[dar/ratio/r max], &one { |f, o| Marks.shape(f, o) })
      filter("setfield", [*ALL, *ALPHA], %w[mode], &one { |f, o| Marks.setfield(f, o, "mode") })
      filter("setrange", ALL, %w[range], &one { |f, o| Marks.setrange(f, o) })
      filter("setparams", [*ALL, *ALPHA], %w[field_mode range color_primaries color_trc colorspace], &one { |f, o| Marks.setparams(f, o) })
    end
  end
end
