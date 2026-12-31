# frozen_string_literal: true
# The GStreamer element of tools/vision-gst: what a pipeline makes of frames against the same filters in ONNX Runtime.
#
# VISION_GST=DIR has the plugin (tools/vision-gst/build.sh). Exit 77 without GStreamer. The frames have GStreamer's own layout,
# with rows that are filled up to 4 bytes, so sizes that are no multiple of 4 test the copies.
require "etc"
require "open3"
require "timeout"
require "tmpdir"
require_relative "../../../scripts/uopgen/vision"
require_relative "peer"

module Gst
  V = UopGen::Vision

  GST = { "gray" => "gray8", "gbrp" => "gbr", "yuv420p" => "i420", "yuv422p" => "y42b", "yuv444p" => "y444", "rgb24" => "rgb",
          "bgr24" => "bgr", "rgba" => "rgba", "bgra" => "bgra", "argb" => "argb", "abgr" => "abgr", "bgr0" => "bgrx",
          "gbrap" => "gbra", "yuva420p" => "a420" }.freeze
  CASES = [["yuv420p", 64, 48, "boxblur=2,hue=s=1.4"], ["yuv420p", 53, 37, "removegrain=2,scale=31:45"], ["yuv422p", 61, 30, "unsharp"],
           ["yuv444p", 33, 20, "format=gbrp"], ["gray", 49, 31, "sobel"], ["gbrp", 35, 22, "colorbalance=rs=.3:bh=-.2,rgbashift=3:1"],
           ["rgb24", 45, 20, "huesaturation=40"], ["bgr24", 46, 33, "scale=flags=accurate_rnd,format=yuv420p"],
           ["yuv420p", 66, 50, "format=rgb24,colortemperature=4000"], ["yuv420p", 64, 48, "split[a][b];[b]hflip[c];[a][c]hstack"],
           ["yuv444p", 34, 22, "format=gray"], ["rgba", 47, 31, "colorkey=red:.4:.2"], ["bgr0", 40, 30, "xbr=2"],
           ["yuv420p", 64, 48, "format=rgba"], ["yuva420p", 52, 38, "lumakey=.4:.2:.1"], ["gbrap", 45, 32, "alphaextract"],
           ["yuv420p", 320, 240, "transpose=1,cas=0.5"]].freeze
  FRAMES = 5

  @fail = 0

  class << self
    attr_reader :fail_count
  end

  module_function

  def expect(name, ok, why = "")
    return if ok

    @fail += 1
    puts "FAIL #{name}  #{why}"
  end

  # [rows, bytes of a row, bytes with the filling, rows it takes] of each plane of a frame as GStreamer lays it out
  def layout(fmt, w, h)
    f = V::FFmpeg::Frame.new(fmt, w, h)
    return [[h, f.sub.size * w, (f.sub.size * w + 3) & -4, h]] if V::FFmpeg::PACKED.include?(fmt)

    f.sub.each_with_index.map do |(sw, sh), p|
      rows, cols = f.size(p)
      width = (sw > 0 ? (w + 1) & -2 : w) >> sw
      height = (sh > 0 ? (h + 1) & -2 : h) >> sh
      [rows, cols, (width + 3) & -4, sh > 0 || f.sub.none? { |s| s[1] > 0 } ? height : (h + 1) & -2]
    end
  end

  def pack(fmt, w, h, planes)
    planes.zip(layout(fmt, w, h)).map do |x, (rows, cols, stride, height)|
      full = "\xAA".b * (height * stride)
      rows.times { |r| full[r * stride, cols] = x.byteslice(r * cols, cols) }
      full
    end.join
  end

  def unpack(fmt, w, h, data, frames)
    parts = layout(fmt, w, h)
    size = parts.sum { |*, stride, height| stride * height }
    raise V::Error, "#{data.bytesize} bytes against #{frames} frames of #{size}" unless data.bytesize == size * frames

    Array.new(frames) do |i|
      at = i * size
      parts.map do |rows, cols, stride, height|
        plane = Array.new(rows) { |r| data.byteslice(at + r * stride, cols) }.join
        at += stride * height
        plane
      end
    end
  end

  def which(name) = ENV["PATH"].split(File::PATH_SEPARATOR).any? { |d| File.executable?(File.join(d, name)) }

  # [stdout, stderr, status]; killed after 100 seconds
  def launch(plugin, *args)
    env = { "GST_PLUGIN_PATH" => plugin, "GST_REGISTRY" => File.join(plugin, "registry.bin") }
    Open3.popen3(env, "gst-launch-1.0", *args) do |i, o, e, t|
      i.close
      out = Thread.new { o.read }
      err = Thread.new { e.read }
      unless t.join(100)
        Process.kill(:KILL, t.pid)
        raise Timeout::Error, "gst-launch-1.0 took over 100 s"
      end
      [out.value, err.value, t.value]
    end
  end

  def main
    unless which("gst-launch-1.0")
      puts "skipped: gst (needs gst-launch-1.0)"
      return 77
    end
    plugin = ENV["VISION_GST"]
    if plugin.to_s.empty?
      puts "skipped: gst (needs VISION_GST, the directory of tools/vision-gst's element)"
      return 77
    end
    Dir.mktmpdir do |d|
      model = lambda do |fmt, w, h, graph, name|
        m = V::FFmpeg.to_model(["ffmpeg", "-f", "rawvideo", "-pix_fmt", fmt, "-s", "#{w}x#{h}", "-i", "-", "-filter_complex", graph,
                                "-f", "rawvideo", "-"])
        so = File.join(d, "#{name}.so")
        V::Host.build(V::Host.render(m), so, ["-O1", "-fopenmp"])
        [m, so]
      end
      built = CASES.each_with_index.map do |(fmt, w, h, graph), i|
        model.(fmt, w, h, graph, "k#{i}")
      rescue V::Error => e
        e.message
      end

      run = lambda do |i, peer|
        fmt, w, h, graph = CASES[i]
        return built[i] if built[i].is_a?(String)

        m, so = built[i]
        rng = Random.new(i)
        shapes = V::FFmpeg::Frame.new(fmt, w, h).shape
        frames = Array.new(FRAMES) { shapes.map { |s| rng.bytes(s.inject(:*)) } }
        a, b = %w[a b].map { |n| File.join(d, "#{n}#{i}") }
        File.binwrite(a, frames.map { |x| pack(fmt, w, h, x) }.join)
        out, err, status = launch(plugin, "-v", "filesrc", "location=#{a}", "!", "rawvideoparse", "format=#{GST[fmt]}", "width=#{w}",
                                  "height=#{h}", "framerate=30000/1001", "!", "visionfilter", "location=#{so}", "threads=#{1 + i % 3}",
                                  "!", "identity", "silent=false", "!", "filesink", "location=#{b}")
        return err unless status.success?

        ofmt, size = m.meta["video"].split.values_at(2, 3)
        ow, oh = size.split("x").map(&:to_i)
        bytes = V::Onnx.serialize(m)
        images = m.graph.inputs.reject { |v| m.graph.initializers.key?(v.name) }.map(&:name)
        return "the frame rate is lost" unless out =~ %r{visionfilter0.GstPad:src: caps = .*framerate=\(fraction\)30000/1001}

        pts = out.scan(/pts: \d+:\d+:(\d+\.\d+)/).map { |(t)| (t.to_f * 30000 / 1001 + 0.5).to_i }
        return "the time stamps are lost" unless pts == (0...FRAMES).to_a

        made = unpack(ofmt, ow, oh, File.binread(b), FRAMES)
        frames.zip(made).each do |x, y|
          feeds = images.zip(x, shapes).to_h do |name, data, s|
            [name, Peer::Array_.new("uint8", V::FFmpeg::PACKED.include?(fmt) ? [1, *s] : [1, 1, *s], data)]
          end
          want = peer.run(bytes, feeds)
          return "other pixels" unless want.size <= y.size && want.zip(y).all? { |p, q| p.bytes == q }
        end
        ""
      end
      queue = Queue.new
      CASES.each_index { |i| queue << i }
      queue.close
      why = Array.new(CASES.size)
      Array.new(Etc.nprocessors) do
        Thread.new do
          peer = Peer.new
          while (i = queue.pop)
            why[i] = begin
              run.(i, peer)
            rescue V::Error, Peer::Error, Timeout::Error => e
              e.message
            end
          end
        ensure
          peer&.close
        end
      end.each(&:join)
      CASES.zip(why) { |(fmt, w, h, graph), y| expect("#{fmt} #{w}x#{h} #{graph}", y.empty?, y) }

      # colours: what is said of them stays between Y'CbCr formats, and is what the filters make of them otherwise
      source = ["videotestsrc", "num-buffers=2", "!"]
      [["negate", "colorimetry=bt709", "bt709"], ["setparams=range=pc:colorspace=bt709", "colorimetry=bt601", "1:3:16:4"],
       ["format=gbrp", "colorimetry=bt601", nil]].each do |graph, caps, want|
        _, so = model.("yuv420p", 64, 48, graph, "c")
        out, err, = launch(plugin, "-v", *source, "video/x-raw,format=I420,width=64,height=48,#{caps}", "!", "visionfilter",
                           "location=#{so}", "!", "fakesink")
        line = out[/visionfilter0.GstPad:src: caps = (.*)/, 1]
        has = line && line[/colorimetry=\(string\)([\w:]+)/, 1]
        expect("the colours after #{graph}", line && (want ? has == want : [nil, "sRGB", "1:1:5:1"].include?(has)), "#{has} #{err}")
      end
      # what does not fit is refused, and nothing crashes. A source that can make any size makes the kernel's
      _, so = model.("yuv420p", 64, 48, "negate", "r")
      other = File.join(d, "other.so")
      _, st = Open3.capture2("cc", "-shared", "-x", "c", "-", "-o", other, stdin_data: "int x;")
      raise "cc failed" unless st.success?

      _, over_time = model.("yuv420p", 64, 48, "yadif", "t")
      [["a filter over time", [*source, "visionfilter", "location=#{over_time}", "!", "fakesink"], "over time"],
       ["any size", [*source, "visionfilter", "location=#{so}", "!", "fakesink"], nil],
       ["another size", [*source, "video/x-raw,format=I420,width=66,height=48", "!", "visionfilter", "location=#{so}", "!", "fakesink"],
        "could not link|negotiat"],
       ["another format", [*source, "video/x-raw,format=RGB,width=64,height=48", "!", "visionfilter", "location=#{so}", "!", "fakesink"],
        "could not link|negotiat"],
       ["no location", [*source, "visionfilter", "!", "fakesink"], "location is not set"],
       ["no file", [*source, "visionfilter", "location=/nowhere.so", "!", "fakesink"], "nowhere"],
       ["another library", [*source, "visionfilter", "location=#{other}", "!", "fakesink"], "was not made by"]].each do |name, args, said|
        _, err, status = launch(plugin, *args)
        ok = said ? status.exitstatus.to_i > 0 && Regexp.new(said).match?(err) : status.success?
        expect(name, ok, "#{status.exitstatus || "signal #{status.termsig}"} #{err}")
      end
    end
    puts "#{@fail.zero? ? 'ok' : 'FAIL'}: #{CASES.size} pipelines of the GStreamer element, its colours and what it refuses"
    @fail.zero? ? 0 : 1
  end
end

exit(Gst.main) if $PROGRAM_NAME == __FILE__
