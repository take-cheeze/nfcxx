#!/usr/bin/env ruby
# frozen_string_literal: true
# Instance traces for tests/antt/run.sh, the matmul of tests/uop/validate/test_validate.rb (tile 3, DMA overlap), as
# `nfcxx_ir poly` and scripts/uopgen/antt_trace.rb read them. `ok` is the trace as written; `moved` puts the target's first
# instance at the end, after whatever reads it, which a valid reordering cannot do. `small` is a 2x3 by 3x4 matmul, tile 2.
#   ruby tests/antt/mktrace.rb ok|moved|small OUT
require "stringio"
require_relative "../../scripts/uopgen/fuzz"

kind, out = ARGV
abort "usage: mktrace.rb ok|moved|small OUT" unless %w[ok moved small].include?(kind) && out
g = UopGen::Fuzz::G.new(Random.new(1))
if kind == "small"
  g.roots << g.matmul(g.var([2, 3]), g.var([3, 4]))
  opts = { tile: 2, dma: true }
else
  c = g.matmul(g.var([5, 8]), g.var([8, 40]))
  g.roots << g.alu("ADD", c, g.const(3, [5, 40]))
  opts = { tile: 3, dma: true }
end
rep = UopGen::Validate.check(UopGen::Graph.load(StringIO.new(g.to_json)), target: "hexagon", opts: opts)
text = UopGen::Validate.trace(rep)
if kind == "moved"
  lines = text.lines
  t = lines.index { |l| l.start_with?("target") }
  text = (lines[0..t] + lines[t + 2..] + [lines[t + 1]]).join
end
File.write(out, text)
