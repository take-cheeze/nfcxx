# frozen_string_literal: true
# Milliseconds a 1080p gray frame takes: ONNX Runtime on the model of a filter chain, against the ffmpeg filter itself
# (its `bench` filter around the chain) and OpenCV, all on THREADS threads (default 4). The outputs of ONNX Runtime and
# ffmpeg are compared too.
#
# VISION_OPS=LIBRARY (tools/vision-ops/build.sh) adds a column: the model with a node for each filter, which that
# library's kernels run.
#
# `code` is the program that scripts/uopgen/vision/host.rb makes of the model, on THREADS threads. `AVX2` is the same
# without AVX-512. `1 thread` is `code` on one.
#
# ONNX Runtime and OpenCV run in peer.py, which times them itself; `code` is timed here, on memory that is already filled.
require "open3"
require "tmpdir"
require_relative "check"
require_relative "../../../scripts/uopgen/vision/model"
require_relative "../../../scripts/uopgen/vision/cv"

module Bench
  V = UopGen::Vision
  CV = V::OpenCV
  Arr = Peer::Array_

  LIBRARY = ENV["VISION_OPS"]
  H = 1080
  W = 1920
  THREADS = Integer(ENV.fetch("THREADS", "4"))
  ROUNDS = 3

  module_function

  def peer = Check.peer

  def median(ts)
    s = ts.sort
    (s[(s.size - 1) / 2] + s[s.size / 2]) / 2.0
  end

  def median_ms(n)
    median(Array.new(n) do
      t = Process.clock_gettime(Process::CLOCK_MONOTONIC)
      yield
      (Process.clock_gettime(Process::CLOCK_MONOTONIC) - t) * 1e3
    end)
  end

  def ffmpeg_ms(chain, fmt = "gray", after = "null")
    cmd = [Check.ffmpeg, "-hide_banner", "-filter_threads", THREADS.to_s, "-f", "lavfi", "-i", "testsrc2=s=#{W}x#{H}:r=60:d=0.7",
           "-vf", "format=#{fmt},bench=start,#{chain},#{after},bench=stop", "-f", "null", "-"]
    _, err, status = Open3.capture3(*cmd)
    raise "ffmpeg #{chain}: #{err}" unless status.success?

    Float(err.scan(/avg:([0-9.]+)/)[-1][0]) * 1e3
  end

  # A model (bytes) in a file, so that peer.py keeps its session
  def file(bytes)
    path = File.join(@dir, "model#{@count = @count.to_i + 1}.onnx")
    File.binwrite(path, bytes)
    path
  end

  # [the fastest code, one thread of it, without AVX-512], and each as a lambda that runs it on the images' bytes
  def codes(model, images)
    [[THREADS], [1], [THREADS, ["-O3", "-mavx2", "-fopenmp"]]].map { |args| V::Host.load(model, *args) }.map do |k|
      ins = images.map { |a| V::Host.memory(a.bytes.bytesize).tap { |p| p[0, a.bytes.bytesize] = a.bytes } }
      outs = k.outputs.map { |s| V::Host.memory(k.bytes(s)) }
      run = -> { k.call_at(ins, outs) }
      result = lambda do
        run.()
        outs.zip(k.outputs).map { |p, s| p[0, k.bytes(s)] }.join
      end
      [run, result]
    end
  end

  def feeds(model, images)
    names = model.graph.inputs.reject { |v| model.graph.initializers.key?(v.name) }.map(&:name)
    names.zip(images).to_h { |n, a| [n, Arr.new(a.dtype, a.shape.size == 2 ? [1, 1, *a.shape] : [1, *a.shape], a.bytes)] }
  end

  def onnx(path, feeds, n = 0, library: nil)
    got, ms = peer.time_run(path, feeds, n:, library:, threads: THREADS)
    [got.map(&:bytes).join, ms]
  end

  def columns(c, o) = format("%8.3f  %8.3f %7.3f %9.1fx", c[0], c[1], c[2], o / c[0])

  # --- front.py's functions that are timed

  def ones(cv, n)
    cv.equal?(CV) ? Array.new(n) { [1] * n } : Arr.new("uint8", [n, n], "\x01".b * (n * n))
  end

  FUNCTIONS = {
    "unsharp" => ->(cv, a) { cv.add(a, cv.subtract(a, cv.GaussianBlur(a, [5, 5], 0))) },
    "document" => lambda do |cv, a|
      cv.threshold(cv.absdiff(cv.dilate(a, Bench.ones(cv, 5)), cv.GaussianBlur(a, [5, 5], 0)), 30, 255, CV::THRESH_BINARY_INV)[1]
    end,
    "BLACKHAT" => lambda do |cv, a|
      cv.morphologyEx(a, CV::MORPH_BLACKHAT, cv.getStructuringElement(CV::MORPH_RECT, [3, 3]), iterations: 2)
    end,
    "motion" => lambda do |cv, a, b|
      diff = cv.absdiff(cv.GaussianBlur(a, [5, 5], 0), cv.GaussianBlur(b, [5, 5], 0))
      cv.dilate(cv.threshold(diff, 25, 255, CV::THRESH_BINARY)[1], nil)
    end,
  }.freeze

  def main
    Dir.mktmpdir do |dir|
      @dir = dir
      x = Check.noise(H, W)
      gain = Check.ff_table("val*0.8+7")
      dark = Check.ff_table("val*val/255")
      lut = ->(t) { Arr.new("uint8", [256], t.split.drop(1).map(&:to_i).pack("C*")) }
      box = ones(nil, 3)
      g3, g5, b7 = [[1, 2, 1], [1, 2, 3, 2, 1], [1] * 7].map { |v| Check.outer(v) }
      cases = [["negate", ["negate"], ->(cv, a) { cv.bitwise_not(a) }],
               ["lut=c0=val*0.8+7", [gain], ->(cv, a) { cv.LUT(a, lut.(gain)) }],
               ["lut=c0=val*val/255", [dark], ->(cv, a) { cv.LUT(a, lut.(dark)) }],
               ["hflip", ["hflip"], ->(cv, a) { cv.flip(a, 1) }]]
      [g3, g5, b7].each do |k|
        ff, ours = Check.ff_conv(k)
        v = k.split.map(&:to_i)
        n = Integer.sqrt(v.size)
        m = Arr.new("float64", [n, n], v.map { |e| e.to_f / v.sum }.pack("E*"))
        cases << [ff, [ours], ->(cv, a) { cv.filter2D(a, -1, m) }]
      end
      cases << ["dilation", ["ff.dilation"], ->(cv, a) { cv.dilate(a, box) }]
      cases << ["erosion,dilation", ["ff.erosion", "ff.dilation"], ->(cv, a) { cv.dilate(cv.erode(a, box), box) }]
      c5 = Check.ff_conv(g5)
      cases << ["negate,lut=c0=val*0.8+7,negate,lut=c0=val*0.8+7", ["negate", gain, "negate", gain],
                ->(cv, a) { cv.LUT(cv.bitwise_not(cv.LUT(cv.bitwise_not(a), lut.(gain))), lut.(gain)) }]
      cases << ["hflip,vflip,#{c5[0]},hflip,vflip,lut=c0=val*0.8+7,crop=960:540:0:0",
                ["hflip", "vflip", c5[1], "hflip", "vflip", gain, "crop 0 0 540 960"], nil]

      printf("%-52s %8s %8s %8s     code  1 thread    AVX2  ONNX/code  kernels\n", "ffmpeg filter", "ffmpeg", "OpenCV", "ONNX")
      cases.each do |ff, ours, cv|
        model = V::Define.parsed(bytes = V::Define.build(x.shape, ours))
        path = file(bytes)
        codes = codes(model, [x])
        feed = feeds(model, [x])
        custom = LIBRARY && file(V::Define.build_custom(x.shape, ours))
        got = onnx(path, feed)[0]
        shape = model.graph.outputs[0].dims[2..]
        raise "#{ff}: ffmpeg differs" unless got == Check.ffmpeg_run(x, ff, shape).bytes
        raise "#{ff}: the code differs" unless codes.all? { |_, result| result.() == got }
        raise "#{ff}: the kernels differ" unless !custom || onnx(custom, feed, library: LIBRARY)[0] == got

        t_ff, t_cv, t_ox, t_k = [], [], [], []
        t_c = codes.map { [] }
        ROUNDS.times do
          t_ff << ffmpeg_ms(ff)
          t_ox << onnx(path, feed, 15)[1]
          codes.zip(t_c) { |(run, _), ts| ts << median_ms(25, &run) }
          t_k << onnx(custom, feed, 15, library: LIBRARY)[1] if custom
          t_cv << peer.cv_program(cv, [x], n: 15, threads: THREADS)[1] if cv
        end
        o = median(t_ox)
        c = t_c.map { |t| median(t) }
        name = ff.size < 52 ? ff : "#{ff[0, 49]}..."
        cv_ms, k_ms = [t_cv, t_k].map { |t| t.empty? ? "-" : format("%.2f", median(t)) }
        printf("%-52s %8.2f %8s %8.2f %s  %7s\n", name, median(t_ff), cv_ms, o, columns(c, o), k_ms)
        $stdout.flush
      end

      y = Arr.new("uint8", [H, W], (0...H).map { |r| row = x.bytes.byteslice(r * W, W); row.byteslice(-3, 3) + row.byteslice(0, W - 3) }.join)
      printf("\n%-52s %8s %8s %8s     code  1 thread    AVX2  ONNX/code\n", "OpenCV function (front.py), traced", "", "OpenCV", "ONNX")
      FUNCTIONS.each do |name, f|
        images = name == "motion" ? [x, y] : [x]
        bytes = CV.trace(f.curry[CV], *images.map(&:shape))
        model = V::Define.parsed(bytes)
        path = file(bytes)
        codes = codes(model, images)
        feed = feeds(model, images)
        want = peer.cv_program(f, images, threads: THREADS)[0][0].bytes
        raise "#{name}: differs" unless [onnx(path, feed)[0], *codes.map { |_, result| result.() }].all? { |g| g == want }

        cv = peer.cv_program(f, images, n: 25, threads: THREADS)[1]
        o = onnx(path, feed, 25)[1]
        c = codes.map { |run, _| median_ms(25, &run) }
        printf("%-52s %8s %8.2f %8.2f %s\n", name, "", cv, o, columns(c, o))
        $stdout.flush
      end
      colours_and_sizes(x)
    end
  end

  def row(name, bytes, images, want, ff: nil, cv: nil)
    model = V::Define.parsed(bytes)
    path = file(bytes)
    codes = codes(model, images)
    feed = feeds(model, images)
    raise "#{name}: the code differs" unless codes.all? { |_, result| result.() == want }

    o = onnx(path, feed, 15)[1]
    c = codes.map { |run, _| median_ms(15, &run) }
    a, v = [ff&.call, cv&.call].map { |t| t ? format("%.2f", t) : "-" }
    printf("%-52s %8s %8s %8.2f %s\n", name, a, v, o, columns(c, o))
    $stdout.flush
  end

  def colours_and_sizes(x)
    printf("\n%-52s %8s %8s %8s     code  1 thread    AVX2  ONNX/code\n", "colours and sizes", "ffmpeg", "OpenCV", "ONNX")
    rng = Random.new(1)
    [["yuv420p", "scale=1280:720", "yuv420p"], ["yuv420p", "scale=1280:720:flags=bilinear", "yuv420p"],
     ["yuv420p", "scale=3840:2160", "yuv420p"], ["yuv420p", "scale=640:360:flags=area", "yuv420p"],
     ["yuv420p", "scale=1280:720:flags=lanczos+accurate_rnd", "yuv420p"], ["yuv420p", "scale", "rgb24"],
     ["gbrp", "scale", "yuv420p"], ["yuv420p", "scale=1280:720", "gbrp"]].each do |fmt, chain, after|
      images = V::FFmpeg::Frame.new(fmt, W, H).shape.map { |s| Arr.new("uint8", s, rng.bytes(s.inject(:*))) }
      cmd = ["ffmpeg", "-v", "error", "-f", "rawvideo", "-pix_fmt", fmt, "-s", "#{W}x#{H}", "-i", "-", "-vf", "#{chain},format=#{after}",
             "-f", "rawvideo", "-"]
      want, err, status = Open3.capture3(Check.ffmpeg, *cmd.drop(1), stdin_data: images.map(&:bytes).join, binmode: true)
      raise "ffmpeg #{chain}: #{err}" unless status.success?

      bytes = V::Onnx.serialize(V::FFmpeg.to_model(cmd))
      row("#{fmt} #{chain} #{after}", bytes, images, want.b, ff: -> { ffmpeg_ms(chain, fmt, "format=#{after}") })
    end
    b = Arr.new("uint8", [H, W, 3], rng.bytes(H * W * 3))
    size = [1280, 720]
    [["BGR2GRAY", b, ->(cv, a) { cv.cvtColor(a, CV::COLOR_BGR2GRAY) }],
     ["BGR2YCrCb", b, ->(cv, a) { cv.cvtColor(a, CV::COLOR_BGR2YCrCb) }],
     ["YCrCb2BGR", b, ->(cv, a) { cv.cvtColor(a, CV::COLOR_YCrCb2BGR) }],
     ["BGR2HSV", b, ->(cv, a) { cv.cvtColor(a, CV::COLOR_BGR2HSV) }],
     ["resize to 1280x720", x, ->(cv, a) { cv.resize(a, size) }],
     ["resize to 3840x2160", x, ->(cv, a) { cv.resize(a, [3840, 2160]) }],
     ["resize to 640x360, INTER_AREA", x, ->(cv, a) { cv.resize(a, [640, 360], interpolation: CV::INTER_AREA) }],
     ["resize to 1280x720, INTER_NEAREST", x, ->(cv, a) { cv.resize(a, size, interpolation: CV::INTER_NEAREST) }],
     ["resize to 1280x720, 3 channels", b, ->(cv, a) { cv.resize(a, size) }],
     ["BGR2GRAY, resize to 1280x720, GaussianBlur 5", b,
      ->(cv, a) { cv.GaussianBlur(cv.resize(cv.cvtColor(a, CV::COLOR_BGR2GRAY), size), [5, 5], 0) }]].each do |name, image, f|
      want = peer.cv_program(f, [image], threads: THREADS)[0][0].bytes
      row(name, CV.trace(f.curry[CV], image.shape), [image], want, cv: -> { peer.cv_program(f, [image], n: 25, threads: THREADS)[1] })
    end
  end
end

Bench.main if $PROGRAM_NAME == __FILE__
