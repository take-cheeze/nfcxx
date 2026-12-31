# frozen_string_literal: true
# probe of scripts/vision_ffmpeg.py: what builds of one ffmpeg version differ in (see FFmpeg::STOCK).
require "open3"
require_relative "frame"

module UopGen
  module Vision
    module FFmpeg
      PROBED = {}

      module_function

      def probe(ffmpeg = "ffmpeg")
        PROBED[ffmpeg] ||= probe_now(ffmpeg)
      end

      # -> [standard output, whether it ran]
      def pipe(ffmpeg, args, data)
        out, _, status = Open3.capture3(ffmpeg, *args, stdin_data: data, binmode: true)
        [out, status.success?]
      end

      def probe_now(ffmpeg)
        gray = ->(size) { ["-v", "error", "-f", "rawvideo", "-pix_fmt", "gray", "-s", size, "-i", "-"] }
        run = lambda do |row, matrix|
          out, ok = pipe(ffmpeg, [*gray.("#{row.size}x8"), "-vf", "convolution=#{matrix}", "-pix_fmt", "gray", "-f", "rawvideo", "-"],
                         row.pack("C*") * 8)
          raise Error, "#{ffmpeg}: convolution does not run" unless ok

          out.byteslice(4 * row.size, row.size).bytes
        end
        edge = run.((0...20).to_a, "0m='0 0 0 0 0 1 0 0 0'")[19]
        raise Error, "#{ffmpeg} has unknown edges in convolution" unless [18, 19].include?(edge)

        # nothing, if it was built without the filter
        turned, = pipe(ffmpeg, ["-v", "error", "-f", "rawvideo", "-pix_fmt", "rgb24", "-s", "1x1", "-i", "-", "-vf",
                                "huesaturation=50:lightness=1:rw=.8:gw=.1:bw=.1", "-f", "rawvideo", "-"], [200, 50, 20].pack("C*"))
        # row 1 of the first frame, whose other rows are 0. Alone it would be 0 too
        row = "\0".b * 8 + [90].pack("C") * 8 + "\0".b * (8 * 14)
        ends, = pipe(ffmpeg, [*gray.("8x16"), "-vf", "bwdif=0:tff", "-f", "rawvideo", "-"], row * 2)
        geq = lambda do |e|
          out, = pipe(ffmpeg, [*gray.("4x4"), "-vf", "geq=#{e}", "-f", "rawvideo", "-"], (0...160).step(10).to_a.pack("C*"))
          out.byteslice(-1, 1)&.bytes
        end
        alone = ends.byteslice(8, 1).to_s
        [edge == 19 ? "ffmpeg" : "reflect101", run.([100] * 20, "0m='0 0 0 0 1 1 0 0 0':0rdiv=0.25")[4] == 50,
         turned.bytes == [191, 126, 17], alone != "" && alone != "\0".b, geq.("'p(X,Y)'") == [150], geq.("'9-lerp(2,4,.5)'") == [6]]
      end
    end
  end
end
