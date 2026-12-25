#!/usr/bin/env ruby
# frozen_string_literal: true
# export.py's folder -> a tghx artifact for onnx-remote-hexagon-worker (scripts/uopgen/targets/hexagon_convnext.rb).
#
#   build.rb WEIGHTS_DIR OUT.tghx [--pixels] [--keep DIR] [--trace] [--stop N]
#
# --pixels: the input is uint8 [3, 224, 224] pixels instead of normalized float32 (a quarter of the bytes to send);
# --trace: the output is followed by the ticks at which every task and matrix job started and ended (trace.py reads them);
# --stop N: the output is the feature map after N steps (stem, blocks and downsamplings), for comparison with reference.py.
# Needs HEXAGON_SDK_ROOT and HEXAGON_TOOLCHAIN.
require "json"
require "tmpdir"
require_relative "../../../scripts/uopgen/targets/hexagon_convnext"

DG = UopGen::DSPGraph
keep = stop = nil
trace = pixels = false
args = []
it = ARGV.each
loop do
  case (a = it.next)
  when "--keep" then keep = it.next
  when "--stop" then stop = Integer(it.next)
  when "--trace" then trace = true
  when "--pixels" then pixels = true
  else args << a
  end
end
abort "usage: build.rb WEIGHTS_DIR OUT.tghx [--pixels] [--keep DIR] [--trace] [--stop N]" unless args.size == 2
meta = JSON.parse(File.read(File.join(args[0], "meta.json")))
cap, lines, plan = UopGen::HexagonConvNeXt.capture(meta, File.binread(File.join(args[0], "weights.bin")), stop: stop, trace: trace, pixels: pixels)
work = keep || Dir.mktmpdir("lcn-")
begin
  FileUtils.mkdir_p(work)
  DG.emit_capture(work, cap, cap.env)
  DG.build(work, skel_arch: "v68", kernel_arch: "v68", client: false, kernel_extra: ["-mhvx-ieee-fp"])
  DG.pack(work, args[1], lines, "v68")
  puts "#{args[1]}: #{plan.tasks.size} tasks, #{plan.jobs.size} matrix jobs, #{plan.loads.size} loads (#{plan.loads.sum(&:bytes) >> 20} MB)"
ensure
  FileUtils.rm_rf(work) unless keep
end
