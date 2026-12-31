#!/usr/bin/env ruby
# frozen_string_literal: true
# The Ruby port of the vision front end (scripts/uopgen/vision) against the Python one, which is only the oracle here: for each
# command both make a model or both refuse it; the models must be the same bytes, and the C that host_image.rb makes of them the
# same text. With --build, the C is compiled too (CC). Needs python3 with onnx and numpy, and the compiler of lean/Vision
# (VISION_ONNX or `cd lean && lake build vision_onnx`). ONLY=REGEXP picks cases.
require "open3"
require "json"
require "tmpdir"
require_relative "../../../scripts/uopgen/vision"

ROOT = File.expand_path("../../..", __dir__)
V = UopGen::Vision

def cmd(size, fmt, graph, how = "-vf") = "ffmpeg -s #{size} -pix_fmt #{fmt} -f rawvideo -i in.yuv #{how} \"#{graph}\" out.yuv"

CASES = []
%w[gray yuv420p yuv444p gbrp].each do |fmt|
  ["negate", "hflip", "vflip", "crop=40:30:3:5", "limiter=20:200", "lut=val*0.8", "hflip,vflip,negate,crop=iw/2:ih/2",
   "avgblur=3", "avgblur=2:sizeY=4", "median", "boxblur=2:2", "boxblur=3:1:1:1", "null",
   "convolution=0 -1 0 -1 5 -1 0 -1 0:0 -1 0 -1 5 -1 0 -1 0:0 -1 0 -1 5 -1 0 -1 0"].each { |g| CASES << cmd("64x48", fmt, g) }
end
%w[yuv420p yuv422p yuv444p].each do |fmt|
  ["unsharp", "unsharp=7:5:1.5:3:3:-0.5", "eq=contrast=1.2:brightness=0.1", "eq=gamma=1.4:saturation=0.5"].each do |g|
    CASES << cmd("66x50", fmt, g)
  end
end
CASES.concat([
  cmd("48x48", "gray", "transpose"), cmd("64x48", "gbrp", "transpose=2,negate"), cmd("64x48", "yuv444p", "transpose=clock_flip"),
  cmd("63x47", "gray", "convolution='1 2 1 2 4 2 1 2 1',negate"),
  cmd("64x48", "gray", "convolution=1 1 1 1 1 1 1 1 1 1 1 1 1 1 1 1 1 1 1 1 1 1 1 1 1:bias=2"),
  cmd("64x48", "rgb24", "negate"), cmd("64x48", "bgr24", "hflip,vflip"), cmd("64x48", "rgb24", "lutrgb=r=val/2:b=negval"),
  cmd("64x48", "rgba", "negate"), cmd("64x48", "rgb24", "eq=contrast=2"), cmd("64x48", "yuv420p", "negate=components=y+u"),
  cmd("64x48", "yuv420p", "lutyuv=y=gammaval(0.5):u=128"), cmd("64x48", "yuv420p", "lut=c0='clip(val*2,0,255)'"),
  cmd("64x48", "gray", "split[a][b];[b]negate[c];[a][c]hstack", "-filter_complex"),
  cmd("64x48", "yuv420p", "split=3[a][b][c];[a]hflip[d];[b]unsharp[e];[d][e][c]vstack=3", "-filter_complex"),
  cmd("64x48", "rgb24", "split[a][b];[b]vflip[c];[a][c]vstack"),
  "ffmpeg -i in.mp4 -vf format=gray,median -s 64x48 out.mp4",
  "ffmpeg -s hd720 -pix_fmt gray -i in.yuv -vf hflip,negate out.yuv",
  # refusals
  cmd("64x48", "gray", "nosuchfilter"), cmd("64x48", "rgb24", "boxblur"), cmd("64x48", "gray", "crop=100:100"),
  cmd("64x48", "gray", "unsharp"), cmd("64x48", "yuv420p", "unsharp=4:4"), cmd("64x48", "gray", "boxblur=40"),
  cmd("64x48", "gray", "median=radius=2"), cmd("64x48", "yuv420p", "transpose"), cmd("64x48", "gray", "lut=foo"),
  cmd("64x48", "gray", "split[a][b];[a][b]hstack;negate", "-filter_complex")
])

Dir[File.join(__dir__, "ruby_cases/*.rb")].sort.each { |f| eval(File.read(f), binding, f) } # more CASES

PY = <<~'P'
  import sys, json
  sys.path.insert(0, sys.argv[1] + "/scripts")
  import vision_ffmpeg, vision_host
  for i, c in enumerate(json.load(open(sys.argv[2]))):
      try:
          m = vision_ffmpeg.to_model(c)
          open(f"{sys.argv[3]}/{i}.onnx", "wb").write(m.SerializeToString())
          open(f"{sys.argv[3]}/{i}.c", "w").write(vision_host.render(m))
      except ValueError as e:
          open(f"{sys.argv[3]}/{i}.no", "w").write(str(e))
P

Dir[File.join(__dir__, "ruby_cases/*.rb")].sort.each { |f| instance_eval(File.read(f), f) }

cases = ENV["ONLY"] ? CASES.grep(Regexp.new(ENV["ONLY"])) : CASES
build = ARGV.include?("--build")
bad = 0
Dir.mktmpdir do |dir|
  logo = (0...32).flat_map { |y| (0...40).map { |x| (y - 16)**2 + (x - 20)**2 < 60 ? 255 : 0 } }
  File.binwrite("#{dir}/logo.pgm", "P5\n40 32\n255\n".b + logo.pack("C*"))
  cases = cases.map { |c| c.sub("LOGO", "#{dir}/logo.pgm") }
  File.write("#{dir}/cases.json", JSON.generate(cases))
  out, status = Open3.capture2e({ "PYTHONDONTWRITEBYTECODE" => "1" }, "python3", "-c", PY, ROOT, "#{dir}/cases.json", dir)
  abort "python: #{out}" unless status.success?
  cases.each_with_index do |c, i|
    theirs = File.exist?("#{dir}/#{i}.no") ? File.read("#{dir}/#{i}.no") : nil
    why = begin
      model = V::FFmpeg.to_model(c)
      source = V::Host.render(model)
      if theirs
        "Python refuses it (#{theirs}), Ruby does not"
      elsif V::Onnx.serialize(model) != File.binread("#{dir}/#{i}.onnx")
        "the models differ"
      elsif source != File.read("#{dir}/#{i}.c")
        "the C differs"
      elsif build
        V::Host.build(source, "#{dir}/#{i}.so")
        nil
      end
    rescue V::Error => e
      theirs ? nil : "Ruby refuses it: #{e.message}"
    rescue StandardError => e
      "#{e.class}: #{e.message} at #{e.backtrace.first}"
    end
    next unless why

    bad += 1
    puts "FAIL #{c}\n  #{why[0, 300]}"
  end
end
puts "#{cases.size - bad} of #{cases.size} commands the same"
exit(bad == 0 ? 0 : 1)
