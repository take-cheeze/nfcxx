#!/usr/bin/env ruby
# frozen_string_literal: true
# ruby_parity.rb for the filters that count, the scopes and the measures, and what the measures print: the Python model runs in
# ONNX Runtime on a few frames, and both report classes are given the states that it leaves after each. Needs python3 with onnx,
# numpy and onnxruntime, and the compiler of lean/Vision (VISION_ONNX). ONLY=REGEXP picks cases.
require "open3"
require "json"
require "tmpdir"
require_relative "../../../scripts/uopgen/vision"

ROOT = File.expand_path("../../..", __dir__)
V = UopGen::Vision

CASES = []
def add(fmt, graph, size: "64x48", two: false) = CASES << { "fmt" => fmt, "graph" => graph, "size" => size, "two" => two }

add("rgb24", "histeq")
add("bgra", "histeq=strength=0.6:intensity=0.5")
add("abgr", "histeq=strength=1")
add("yuv420p", "midequalizer", two: true)
add("gbrp", "midequalizer=planes=5", two: true)
%w[yuv420p gray gbrp].each do |fmt|
  add(fmt, "histogram")
  add(fmt, "histogram=display_mode=overlay:level_height=64")
  add(fmt, "histogram=display_mode=parade:colors_mode=coloronwhite:scale_height=4")
  add(fmt, "waveform")
  add(fmt, "waveform=mode=row:display=overlay:components=7:mirror=0")
  add(fmt, "waveform=display=parade:components=7:intensity=0.2")
  add(fmt, "thistogram,negate")
  add(fmt, "thistogram=w=7:slide=rscroll:d=parade,negate")
  add(fmt, "thistogram=w=8:slide=scroll:c=1,negate")
end
%w[yuv420p yuv444p gbrp].each do |fmt|
  ["vectorscope", "vectorscope=mode=color", "vectorscope=mode=color2", "vectorscope=mode=color5", "vectorscope=mode=color3:i=0.05"]
    .each { |g| add(fmt, g) }
end
["datascope=s=320x240", "datascope=s=200x100:mode=color:axis=1", "datascope=s=160x96:mode=color2:format=dec:x=3:y=5",
 "datascope=s=64x48:components=5"].each { |g| %w[gray yuv420p bgr24].each { |fmt| add(fmt, g) } }
add("argb", "datascope=s=160x96:mode=color2")
add("yuv420p", "pixscope", size: "640x480")
add("gbrp", "pixscope=x=0.9:y=0.9:w=4:h=3:o=0:wx=0.1", size: "640x480")
add("gray", "pixscope=wx=-0.5:wy=-0.5", size: "640x480")
# refused
add("rgb24", "histeq=antibanding=weak")
add("yuv420p", "histogram=levels_mode=logarithmic")
add("gray", "vectorscope")
add("yuv420p", "thistogram=envelope=1")
add("yuv420p", "pixscope")

%w[gray yuv420p yuv444p gbrp].each do |fmt|
  add(fmt, "split[a][b];[b]negate[c];[a][c]psnr")
  add(fmt, "split[a][b];[b]avgblur=1[c];[a][c]ssim")
  add(fmt, "split[a][b];[b]avgblur=1[c];[a][c]msad")
  add(fmt, "corr", two: true)
  add(fmt, "blurdetect=block_width=16:block_height=12")
  add(fmt, "blockdetect=planes=7:period_max=12")
end
%w[gray yuv420p].each do |fmt|
  add(fmt, "identity", two: true)
  add(fmt, "psnr", two: true)
  add(fmt, "vif", two: true)
  add(fmt, "blackdetect=d=0:pic_th=0.5")
  add(fmt, "bbox=min_val=128")
  add(fmt, "cropdetect=limit=0.3:round=2:skip=0:reset=3")
  add(fmt, "scdet=t=1")
  add(fmt, "freezedetect=d=0.05:n=-40dB")
  add(fmt, "vmafmotion")
  add(fmt, "idet")
  add(fmt, "blackframe=amount=10:thresh=128")
end
add("yuv420p", "siti=print_summary=1")
add("yuv422p", "siti")
add("rgb24", "freezedetect=d=0.01")
add("rgb24", "cropdetect")
add("yuv420p", "scdet=sc_pass=1")
add("gray", "idet=analyze_interlaced_flag=1")

PY = <<~'P'
  import sys, json, fractions, re
  sys.path.insert(0, sys.argv[1] + "/scripts")
  import numpy as np, onnxruntime as ort
  import vision_ffmpeg, vision_ffmpeg_measure, vision_host
  out = sys.argv[3]
  for i, c in enumerate(json.load(open(sys.argv[2]))):
      try:
          timing = (512, fractions.Fraction(12800))
          w, h = (int(v) for v in c["size"].split("x"))
          others = [{"w": w, "h": h, "fmt": c["fmt"], "full": None, "matrix": None, "field": None}]
          if c["two"]:
              m = vision_ffmpeg.frame_model(vision_ffmpeg.filters("[0:v][1:v]" + c["graph"], w, h, c["fmt"], others=others, timing=timing))
          else:
              m = vision_ffmpeg.frame_model(vision_ffmpeg.filters(c["graph"], w, h, c["fmt"], timing=timing))
          open(f"{out}/{i}.onnx", "wb").write(m.SerializeToString())
          open(f"{out}/{i}.c", "w").write(vision_host.render(m))
      except ValueError as e:
          open(f"{out}/{i}.no", "w").write(str(e))
          continue
      reports = vision_ffmpeg_measure.Reports(m)
      if not reports:
          continue
      for r in reports.typed():
          r.types = [("I", True), ("P", False), ("B", False), ("I", True), ("P", False), ("P", False)]
      sess = ort.InferenceSession(m.SerializeToString(), providers=["CPUExecutionProvider"])
      shape = lambda v: [d.dim_value for d in v.type.tensor_type.shape.dim]
      states = [np.zeros(shape(v), np.uint8) for v in m.graph.input if re.fullmatch(r"s\d+", v.name)]
      rng = np.random.default_rng(i)
      frames, dumped = {}, []
      for n in range(6):
          feed = {}
          for v in m.graph.input:
              if re.fullmatch(r"s\d+", v.name):
                  continue
              d = shape(v)
              ramp = (np.add.outer(np.arange(d[2]) * 5, np.arange(d[3]) * 3) % 256).astype(np.uint8)[None, None]
              noisy = (ramp.astype(int) + rng.integers(-6, 7, d)).clip(0, 255).astype(np.uint8)
              if n in (0, 1) or v.name not in frames:
                  frames[v.name] = noisy
              elif n == 3:
                  frames[v.name] = (noisy // 8).astype(np.uint8)
              elif n == 4:
                  frames[v.name] = np.where(np.arange(d[3]) // 8 % 2, 200, 10).astype(np.uint8) * np.ones(d, np.uint8)
              elif n == 5:
                  frames[v.name] = rng.integers(0, 256, d).astype(np.uint8)
              feed[v.name] = frames[v.name]
          feed |= {f"s{k}": s for k, s in enumerate(states)}
          names = [f"s{k}_new" for k in range(len(states))]
          states = sess.run(names, feed)
          reports.frame([s[0, 0] for s in states])
          dumped.append([s.tobytes().hex() for s in states])
      json.dump({"states": dumped, "lines": reports.end()}, open(f"{out}/{i}.report", "w"))
P

cases = ENV["ONLY"] ? CASES.select { |c| "#{c['fmt']} #{c['graph']}".match?(Regexp.new(ENV["ONLY"])) } : CASES
bad = 0
reports = 0
refused = []
Dir.mktmpdir do |dir|
  File.write("#{dir}/cases.json", JSON.generate(cases))
  out, status = Open3.capture2e({ "PYTHONDONTWRITEBYTECODE" => "1" }, "python3", "-c", PY, ROOT, "#{dir}/cases.json", dir)
  abort "python: #{out}" unless status.success?
  cases.each_with_index do |c, i|
    theirs = File.exist?("#{dir}/#{i}.no") ? File.read("#{dir}/#{i}.no") : nil
    why = begin
      w, h = c["size"].split("x").map(&:to_i)
      others = [{ w: w, h: h, fmt: c["fmt"], full: nil, matrix: nil, field: nil }]
      graph = c["two"] ? "[0:v][1:v]#{c['graph']}" : c["graph"]
      model = V::FFmpeg.frame_model(V::FFmpeg.filters(graph, w, h, c["fmt"], others: c["two"] ? others : [], timing: [512, 12_800r]))
      source = V::Host.render(model)
      if theirs
        "Python refuses it (#{theirs}), Ruby does not"
      elsif V::Onnx.serialize(model) != File.binread("#{dir}/#{i}.onnx")
        "the models differ"
      elsif source != File.read("#{dir}/#{i}.c")
        "the C differs"
      elsif File.exist?("#{dir}/#{i}.report")
        said = JSON.parse(File.read("#{dir}/#{i}.report"))
        r = V::Reports.new(model.meta["report"])
        r.typed.each { |t| t.types = [["I", true], ["P", false], ["B", false], ["I", true], ["P", false], ["P", false]] }
        said["states"].each { |states| r.frame(states.map { |s| [s].pack("H*") }) }
        lines = r.finish
        reports += 1
        lines == said["lines"] ? nil : "the reports differ:\n  #{lines.first(4).inspect}\n  Python #{said['lines'].first(4).inspect}"
      end
    rescue V::Error => e
      refused << "#{c['fmt']} #{c['graph']}: #{theirs[0, 90]}" if theirs
      theirs ? nil : "Ruby refuses it: #{e.message}"
    rescue StandardError => e
      "#{e.class}: #{e.message} at #{e.backtrace.first(3).join(' ')}"
    end
    next unless why

    bad += 1
    puts "FAIL #{c['fmt']} #{c['graph']}\n  #{why[0, 600]}"
  end
end
puts refused if ENV["REFUSED"]
puts "#{cases.size - bad} of #{cases.size} cases the same (#{reports} with reports)"
exit(bad == 0 ? 0 : 1)
