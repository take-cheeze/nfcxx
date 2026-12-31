# frozen_string_literal: true
# Parity of the Ruby and the Python front end for what to_model does not take, graphs of several videos (`xfade`, `remap`) or of
# known frame times (`zoompan`): the same model and the same C, or both refuse.
#   VISION_ONNX=.../vision_onnx ruby tests/lean-pathb/vision/ruby_parity_two.rb
require "json"
require "open3"
require "tmpdir"
ROOT = File.expand_path("../../..", __dir__)
require File.join(ROOT, "scripts/uopgen/vision")
V = UopGen::Vision

# [format, w, h, graph, others: [[format, w, h], ...] in place of one video like the first]
CASES = []
%w[fade wipeleft wiperight wipeup wipedown wipetl wipetr wipebl wipebr slideleft slideright slideup slidedown coverleft coverdown
   revealright revealup smoothleft smoothright smoothup smoothdown vertopen vertclose horzopen horzclose diagtl diagtr diagbl diagbr
   circleopen circleclose radial hlslice hrslice vuslice vdslice hlwind hrwind vuwind vdwind fadeblack fadewhite fadegrays distance
   dissolve pixelize circlecrop rectcrop squeezeh squeezev hblur zoomin fadefast fadeslow].each do |t|
  CASES << ["yuv444p", 24, 16, "[0:v][1:v]xfade=transition=#{t}:duration=0.2:offset=0.05"]
end
%w[fadeblack wipeleft fadegrays].each { |t| CASES << ["gbrp", 24, 16, "[0:v][1:v]xfade=#{t}:duration=200ms:offset=0.1"] }
["duration=0.2", "custom", "nothing", "duration=0", "slideleft:offset=0"].each do |a|
  CASES << ["gray", 24, 16, "[0:v][1:v]xfade=#{a}"]
end

%w[rgb24 yuv444p gbrp rgba gray].each do |fmt|
  maps = [["gray16le", 20, 12]] * 2
  CASES << [fmt, 24, 16, "[0:v][1:v][2:v]remap#{fmt == 'gray' ? '=format=gray' : ''}", maps]
  CASES << [fmt, 24, 16, "[0:v][1:v][2:v]remap=fill=green#{fmt == 'gray' ? ':format=gray' : ''}", maps]
end
CASES << ["yuv420p", 24, 16, "[0:v][1:v][2:v]remap", [["gray16le", 20, 12]] * 2]
["zoompan=d=1:s=64x48", "zoompan=z=1.5:x='iw/2-(iw/zoom/2)':y=3:d=1:s=qcif:fps=25", "zoompan=z=2:x=10:y=4:d=1:s=40x30",
 "zoompan=d=1:s=96x64:fps=30", "zoompan=d=2:s=64x48", "zoompan=d=1:z=in"].each { |g| CASES << ["yuv420p", 48, 32, g, []] }

PY = <<~'P'
  import sys, json
  sys.path.insert(0, sys.argv[1] + "/scripts")
  import vision_ffmpeg, vision_host
  for i, (fmt, w, h, graph, *more) in enumerate(json.load(open(sys.argv[2]))):
      try:
          others = [dict(w=b, h=c, fmt=a, full=None, matrix=None, field=None) for a, b, c in (more[0] if more else [(fmt, w, h)])]
          m = vision_ffmpeg.frame_model(vision_ffmpeg.filters(graph, w, h, fmt, timing=(1, 25), others=others))
          open(f"{sys.argv[3]}/{i}.onnx", "wb").write(m.SerializeToString())
          open(f"{sys.argv[3]}/{i}.c", "w").write(vision_host.render(m))
      except ValueError as e:
          open(f"{sys.argv[3]}/{i}.no", "w").write(str(e))
P

bad = refused = 0
Dir.mktmpdir do |dir|
  File.write("#{dir}/cases.json", JSON.generate(CASES))
  out, status = Open3.capture2e({ "PYTHONDONTWRITEBYTECODE" => "1" }, "python3", "-c", PY, ROOT, "#{dir}/cases.json", dir)
  abort "python: #{out}" unless status.success?
  CASES.each_with_index do |(fmt, w, h, graph, more), i|
    theirs = File.exist?("#{dir}/#{i}.no") ? File.read("#{dir}/#{i}.no") : nil
    why = begin
      others = (more || [[fmt, w, h]]).map { |a, b, c| { w: b, h: c, fmt: a, full: nil, matrix: nil, field: nil } }
      model = V::FFmpeg.frame_model(V::FFmpeg.filters(graph, w, h, fmt, timing: [1, 25], others: others))
      source = V::Host.render(model)
      if theirs
        "Python refuses it (#{theirs}), Ruby does not"
      elsif V::Onnx.serialize(model) != File.binread("#{dir}/#{i}.onnx")
        "the models differ"
      elsif source != File.read("#{dir}/#{i}.c")
        "the C differs"
      end
    rescue V::Error => e
      refused += 1
      theirs ? nil : "Ruby refuses it: #{e.message}"
    rescue StandardError => e
      "#{e.class}: #{e.message} at #{e.backtrace.first}"
    end
    next unless why

    bad += 1
    puts "FAIL #{graph}\n  #{why[0, 300]}"
  end
end
puts "#{CASES.size - bad} of #{CASES.size} graphs the same (#{refused} refused by both)"
exit(bad == 0 ? 0 : 1)
