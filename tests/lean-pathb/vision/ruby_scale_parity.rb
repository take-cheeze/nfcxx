#!/usr/bin/env ruby
# frozen_string_literal: true
# What ruby_parity.rb's commands do not reach, against Python as the oracle: the frames of the moving sources, and models of the
# OpenCV operators (CvtColor, InRange, Resize). ONLY=REGEXP picks cases.
require "open3"
require "json"
require "tmpdir"
require_relative "../../../scripts/uopgen/vision"

ROOT = File.expand_path("../../..", __dir__)
V = UopGen::Vision

# [source, format, frames to compare]
MOVING = [
  ["testsrc=s=64x48", "rgb24", 30], ["testsrc=s=320x240:decimals=2:r=30000/1001", "rgb24", 4], ["testsrc=s=17x9", "rgb24", 3],
  ["testsrc2=s=320x240", "rgb24", 4], ["testsrc2=s=99x77", "yuv420p", 6], ["testsrc2=s=64x48:alpha=100", "rgba", 3],
  ["testsrc2=s=64x64", "yuv422p", 3], ["testsrc2=s=64x64", "gbrap", 3], ["testsrc2=s=200x100", "gray", 3],
  ["testsrc2=s=66x66", "yuva420p", 3], ["testsrc2=s=80x70", "yuv440p", 3], ["testsrc2=s=80x70", "bgr24", 3],
  ["allrgb", "rgb24", 1], ["allyuv", "yuv444p", 1], ["allyuv", "gbrp", 1],
  ["cellauto=seed=2:s=40x30", "gray", 40], ["cellauto=pattern=#..#:full=0:scroll=0", "gray", 8], ["cellauto=seed=7:s=33x20:rule=30:stitch=0", "gray", 10],
  ["life=s=40x30:seed=2", "gray", 8], ["life=s=40x30:seed=2:mold=10:life_color=green:mold_color=red", "rgb24", 8],
  ["life=s=40x30:seed=5:rule=B36/S23:stitch=0", "gray", 6], ["sierpinski=s=40x30:seed=3", "rgb24", 6],
  ["sierpinski=s=40x30:seed=3:type=triangle:jump=10", "rgb24", 20],
  ["gradients=s=40x30:seed=1:c0=red:c1=blue", "rgba", 4], ["gradients=s=33x21:seed=2:c0=red:c1=blue:c2=white:nb_colors=3:type=radial", "rgba", 3],
  ["gradients=s=33x21:seed=3:c0=red:c1=blue:type=circular:speed=0.5", "rgba", 3],
  ["gradients=s=33x21:seed=4:c0=red:c1=blue:type=spiral", "rgba", 3],
  *%w[dc_luma dc_chroma freq_luma freq_chroma amp_luma amp_chroma cbp mv ring1 ring2].map { |t| ["mptestsrc=t=#{t}", "yuv420p", 3] },
  ["mptestsrc=m=2", "yuv420p", 24]
]

# [operator, attributes, input planes' size, number of planes]
CV_OPS = []
%w[BGR2GRAY RGB2GRAY GRAY2BGR BGR2RGB BGR2HSV RGB2HSV BGR2HSV_FULL BGR2YCrCb RGB2YCrCb YCrCb2BGR YCrCb2RGB BGR2YUV YUV2BGR
   BGR2LAB].each { |c| CV_OPS << ["CvtColor", { code: c }, [24, 32], c.start_with?("GRAY") ? 1 : 3] }
CV_OPS << ["InRange", { lowerb: [10, 20, 30], upperb: [200, 210, 220] }, [24, 32], 3]
CV_OPS << ["InRange", { lowerb: [10], upperb: [20, 30] }, [24, 32], 1]
%w[INTER_NEAREST INTER_NEAREST_EXACT INTER_LINEAR INTER_LINEAR_EXACT INTER_AREA INTER_CUBIC].each do |k|
  [[32, 24], [16, 12], [53, 41], [64, 48], [8, 8], [21, 16], [1, 1]].each do |w, h|
    CV_OPS << ["Resize", { width: w, height: h, interpolation: k }, [24, 32], 1]
  end
end

PY = <<~'P'
  import sys, json, hashlib
  sys.path.insert(0, sys.argv[1] + "/scripts")
  import numpy as np
  from onnx import helper, TensorProto
  import vision_ffmpeg, vision_onnx
  cases = json.load(open(sys.argv[2]))
  out = {"moving": [], "cv": []}
  for source, fmt, n in cases["moving"]:
      name, _, args = source.partition("=")
      m = helper.make_model(helper.make_graph([], "g", [], []))
      helper.set_model_props(m, {"drawn": json.dumps([[name, args, fmt]])})
      frames = vision_ffmpeg.drawn(m)[0]
      out["moving"].append([hashlib.sha256(b"".join(p.tobytes() for p in next(frames))).hexdigest() for _ in range(n)])
  for i, (op, attrs, (h, w), planes) in enumerate(cases["cv"]):
      try:
          ins = [f"x{p}" for p in range(planes)]
          count = {"CvtColor": 1 if attrs.get("code", "").endswith("GRAY") else 3, "InRange": 1, "Resize": 1}[op]
          outs = [f"y{p}" for p in range(count)]
          oh, ow = (attrs["height"], attrs["width"]) if op == "Resize" else (h, w)
          node = vision_onnx.custom_node(vision_onnx.CV, op, ins, outs, **attrs)
          g = helper.make_graph([node], "g", [helper.make_tensor_value_info(n, TensorProto.UINT8, [1, 1, h, w]) for n in ins],
                                [helper.make_tensor_value_info(n, TensorProto.UINT8, [1, 1, oh, ow]) for n in outs])
          m = vision_onnx.lower(helper.make_model(g, opset_imports=vision_onnx.imports(), ir_version=8))
          open(f"{sys.argv[3]}/{i}.onnx", "wb").write(m.SerializeToString())
          out["cv"].append(None)
      except ValueError as e:
          out["cv"].append(str(e))
  json.dump(out, sys.stdout)
P

pick = ->(list) { ENV["ONLY"] ? list.select { |c| c.to_s.match?(Regexp.new(ENV["ONLY"])) } : list }
moving = pick.(MOVING)
cv = pick.(CV_OPS)
bad = 0
Dir.mktmpdir do |dir|
  File.write("#{dir}/cases.json", JSON.generate(moving: moving, cv: cv))
  out, err, status = Open3.capture3({ "PYTHONDONTWRITEBYTECODE" => "1" }, "python3", "-c", PY, ROOT, "#{dir}/cases.json", dir)
  abort "python: #{err}" unless status.success?
  theirs = JSON.parse(out)
  moving.zip(theirs["moving"]) do |(source, fmt, n), want|
    name, _, args = source.partition("=")
    model = V::Onnx.model(V::Onnx.graph([], "g", [], []), {}, 8)
    model.meta["drawn"] = JSON.generate([[name, args, fmt]])
    got = V::FFmpeg.drawn(model)[0]
    have = Array.new(n) { Digest::SHA256.hexdigest(got.next.join) }
    first = have.zip(want).index { |a, b| a != b }
    next unless first

    bad += 1
    puts "FAIL #{source} #{fmt}: frame #{first} differs"
  rescue V::Error => e
    bad += 1
    puts "FAIL #{source} #{fmt}: #{e.message}"
  end
  cv.zip(theirs["cv"]).each_with_index do |((op, attrs, (h, w), planes), refused), i|
    why = begin
      ins = (0...planes).map { |p| "x#{p}" }
      count = op == "CvtColor" && !attrs[:code].end_with?("GRAY") ? 3 : 1
      outs = (0...count).map { |p| "y#{p}" }
      oh, ow = op == "Resize" ? attrs.values_at(:height, :width) : [h, w]
      node = V::Nodes.custom_node(V::CV, op, ins, outs, **attrs)
      graph = V::Onnx.graph([node], "g", ins.map { |n| V::Onnx.value(n, V::Onnx::UINT8, [1, 1, h, w]) },
                            outs.map { |n| V::Onnx.value(n, V::Onnx::UINT8, [1, 1, oh, ow]) })
      model = V::Onnx.model(graph, V::Nodes.imports, 8)
      V::Nodes.lower(model)
      if refused
        "Python refuses it (#{refused}), Ruby does not"
      elsif V::Onnx.serialize(model) != File.binread("#{dir}/#{i}.onnx")
        "the models differ"
      end
    rescue V::Error => e
      refused ? nil : "Ruby refuses it: #{e.message}"
    rescue StandardError => e
      "#{e.class}: #{e.message} at #{e.backtrace.first}"
    end
    next unless why

    bad += 1
    puts "FAIL #{op} #{attrs}\n  #{why[0, 300]}"
  end
end
puts "#{moving.size + cv.size - bad} of #{moving.size + cv.size} cases the same"
exit(bad == 0 ? 0 : 1)
