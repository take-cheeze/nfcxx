# frozen_string_literal: true
# The specification against the programs it describes: each filter by ffmpeg or OpenCV, and by ONNX Runtime on the model
# that lean/Vision answers. Every pixel must be equal. This is what the proofs cannot say: that Image.lean reads the C source
# right, that Onnx.lean reads the ONNX one right, and that Text.lean prints what was proved.
#
#     ruby check.rb [ffmpeg] [opencv]     (default: both; FFMPEG=PATH is the ffmpeg to compare with)
require "open3"
require_relative "../../../scripts/uopgen/vision"
require_relative "../../../scripts/uopgen/vision/define"
require_relative "peer"

module Check
  Arr = Peer::Array_
  V = UopGen::Vision

  module_function

  def rng = @rng ||= Random.new(7)
  def peer = @peer ||= Peer.new

  # An image [h, w] of uint8 from its numbers or bytes
  def image(h, w, data) = Arr.new("uint8", [h, w], data.is_a?(String) ? data : data.pack("C*"))

  def noise(h, w) = image(h, w, rng.bytes(h * w))

  def images(h, w)
    ends = image(h, w, Array.new(h * w) { rng.rand(2) * 255 }) # the greatest sums, and most of the clipping
    ramp = image(h, w, Array.new(h * w) { |i| i % 256 }) # every value
    [noise(h, w), ends, ramp]
  end

  def onnx_run(x, filters)
    got = peer.run(V::Define.build(x.shape, filters), { "x" => Arr.new("uint8", [1, 1, *x.shape], x.bytes) })[0]
    Arr.new(got.dtype, got.shape[2..], got.bytes)
  end

  def ffmpeg = ENV.fetch("FFMPEG", "ffmpeg")

  def ffmpeg_run(x, chain, shape = nil)
    h, w = x.shape
    cmd = [ffmpeg, "-v", "error", "-f", "rawvideo", "-pix_fmt", "gray", "-s", "#{w}x#{h}", "-i", "-", "-vf", chain,
           "-pix_fmt", "gray", "-f", "rawvideo", "-"]
    got, err, status = Open3.capture3(*cmd, stdin_data: x.bytes, binmode: true)
    raise "ffmpeg #{chain}: #{err}" unless status.success?

    shape ||= x.shape
    raise "ffmpeg #{chain}: #{got.bytesize} bytes for #{shape}" unless got.bytesize == shape.inject(:*)

    image(*shape, got)
  end

  # The table ffmpeg makes of a lut expression, read off a ramp.
  def ff_table(expr)
    ramp = image(16, 16, (0..255).to_a)
    "table #{ffmpeg_run(ramp, "lut=c0=#{expr}").bytes.bytes.join(' ')}"
  end

  # How this ffmpeg reads past the right edge in `convolution`: the source of 6.1.1 repeats the last pixel, but not all
  # builds do. The kernel copies the right neighbour.
  def ff_border
    @ff_border ||= begin
      x = image(8, 20, Array.new(8 * 20) { |i| i % 20 })
      { 19 => "ffmpeg", 18 => "reflect101" }.fetch(ffmpeg_run(x, "convolution=0m='0 0 0 0 0 1 0 0 0'").bytes.getbyte(4 * 20 + 19))
    end
  end

  # Whether `rdiv` does anything: 6.1.1 sets it to 0 when it reads the matrix, and so always divides by the sum.
  def ff_reads_rdiv?
    return @ff_reads_rdiv if defined?(@ff_reads_rdiv)

    x = image(8, 8, [100] * 64)
    @ff_reads_rdiv = ffmpeg_run(x, "convolution=0m='0 0 0 0 1 1 0 0 0':0rdiv=0.25").bytes.getbyte(4 * 8 + 4) == 50
  end

  # [ffmpeg's text, ours] for a square matrix; rdiv as ffmpeg takes it when it is not given.
  def ff_conv(matrix, rdiv = nil, bias = 0)
    m = matrix.split.map(&:to_i)
    r = (Integer.sqrt(m.size) - 1) / 2
    f = V.f32(rdiv && ff_reads_rdiv? ? rdiv : 1.0 / (m.sum.zero? ? 1 : m.sum))
    exact = f.to_r
    num, den = exact.numerator, exact.denominator
    s = den.bit_length - 1
    text = "convolution=0m='#{matrix}':0bias=#{bias}#{rdiv ? ":0rdiv=#{rdiv}" : ''}"
    [text, "ff.convolution #{ff_border} #{r} #{num} #{s} #{bias * den} #{matrix}"]
  end

  def outer(v) = v.flat_map { |a| v.map { |b| a * b } }.join(" ")

  def ffmpeg_cases(h, w)
    one = [ff_conv(outer([1, 2, 1])), ff_conv(outer([1, 1, 1])), ff_conv(outer([1, 2, 3, 2, 1])),
           ff_conv(outer([1, 4, 6, 4, 1])), ff_conv(outer([1] * 7)), ff_conv("0 -1 0 -1 5 -1 0 -1 0"),
           ff_conv("1 0 -1 2 0 -2 1 0 -1", nil, 128), ff_conv("-2 -1 0 -1 1 1 0 1 2"), ff_conv("1 2 1 0 0 0 -1 -2 -1", 0.25, 7),
           ff_conv(outer([1, 2, 1]), 0.1, 3)]
    one += [["negate", "negate"], ["hflip", "hflip"], ["vflip", "vflip"], ["erosion", "ff.erosion"], ["dilation", "ff.dilation"]]
    one += ["val*0.8+7", "255-val*0.5", "val*val/255", "clip(val\\,16\\,235)", "val*1.7-40"].map { |e| ["lut=c0=#{e}", ff_table(e)] }
    out = one.map { |ff, ours| [ff, [ours], nil] }
    out << ["transpose=dir=cclock_flip", ["transpose"], [w, h]]
    out << ["crop=#{w - 9}:#{h - 5}:4:3:exact=1", ["crop 3 4 #{h - 5} #{w - 9}"], [h - 5, w - 9]]
    out << ["negate,hflip,lut=c0=val*0.8+7,erosion,dilation,vflip,#{one[2][0]}",
            ["negate", "hflip", ff_table("val*0.8+7"), "ff.erosion", "ff.dilation", "vflip", one[2][1]], nil]
  end

  def cv(fn, *args, **kwargs) = peer.cv(fn, *args, **kwargs)[0]

  def box(r) = image(2 * r + 1, 2 * r + 1, [1] * (2 * r + 1)**2)

  def cv_cases(x)
    out = [["negate", cv("bitwise_not", x)]]
    [[100, 255], [0, 200], [254, 17]].each do |t, m|
      %w[binary binary_inv trunc tozero tozero_inv].each do |kind|
        out << ["threshold #{kind} #{t} #{m}", peer.cv("threshold", x, t, m, "cv2.THRESH_#{kind.upcase}")[1]]
      end
    end
    table = Arr.new("uint8", [256], rng.bytes(256))
    out << ["table #{table.bytes.bytes.join(' ')}", cv("LUT", x, table)]
    out << ["vflip", cv("flip", x, 0)] << ["hflip", cv("flip", x, 1)] << ["transpose", cv("transpose", x)]
    %w[reflect101 reflect replicate wrap].each do |kind|
      out << ["border #{kind} 3 5 7 2", cv("copyMakeBorder", x, 3, 5, 7, 2, "cv2.BORDER_#{kind.upcase}")]
    end
    [3, 5].each { |n| out << ["cv.gaussian #{n}", cv("GaussianBlur", x, [n, n], 0)] }
    (1..3).each do |r|
      out << ["cv.blur #{r}", cv("blur", x, [2 * r + 1, 2 * r + 1])]
      out << ["cv.erode #{r}", cv("erode", x, box(r))]
      out << ["cv.dilate #{r}", cv("dilate", x, box(r))]
    end
    [["0 -1 0 -1 5 -1 0 -1 0", 1], ["1 0 -1 2 0 -2 1 0 -1", 2], [outer([1, 2, 1]), 16], ["1 1 1 1 1 1 1 1 0", 8]].each do |k, d|
      m = Arr.new("float64", [3, 3], k.split.map { |v| v.to_i.to_f / d }.pack("E*"))
      out << ["cv.filter2d 1 #{d} #{k}", cv("filter2D", x, -1, m)]
    end
    chain = cv("flip", cv("erode", cv("GaussianBlur", cv("bitwise_not", cv("flip", x, 1)), [5, 5], 0), box(1)), 0)
    out << [["hflip", "negate", "cv.gaussian 5", "cv.erode 1", "vflip"], chain]
  end

  def differ(got, want)
    return "shape #{got.shape}" unless got.shape == want.shape

    "#{got.bytes.each_byte.zip(want.bytes.each_byte).count { |a, b| a != b }} pixels differ"
  end

  def main(argv)
    which = argv.empty? ? %w[ffmpeg opencv] : argv
    bad = count = 0
    compare = lambda do |name, x, filters, want|
      count += 1
      ok, why = begin
        got = onnx_run(x, filters)
        [got.shape == want.shape && got.bytes == want.bytes, -> { differ(got, want) }]
      rescue V::Error, Peer::Error => e
        [false, -> { e.message }]
      end
      unless ok
        bad += 1
        puts "FAIL #{name[0, 70]} on #{x.shape}: #{why.()}"
      end
    end

    [[67, 50], [96, 131], [9, 16]].each do |size|
      images(*size).each do |x|
        if which.include?("ffmpeg") && size[0] > 9
          ffmpeg_cases(*size).each { |ff, ours, shape| compare.("ffmpeg #{ff}", x, ours, ffmpeg_run(x, ff, shape)) }
        end
        next unless which.include?("opencv")

        cv_cases(x).each do |ours, want|
          ours = [ours] if ours.is_a?(String)
          compare.("opencv #{ours[0]}", x, ours, want)
        end
      end
    end
    puts "the border of this ffmpeg's convolution: #{ff_border} #{ff_reads_rdiv? ? '' : '(it ignores rdiv)'}" if which.include?("ffmpeg")
    puts "#{count - bad} of #{count} comparisons are equal in every pixel (#{which.join(' and ')})"
    bad != 0
  end
end

exit(Check.main(ARGV) ? 1 : 0) if $PROGRAM_NAME == __FILE__
