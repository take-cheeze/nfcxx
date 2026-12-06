#!/usr/bin/env ruby
# frozen_string_literal: false
# uopgen: nfcuop's kernel generator as a script (docs/notes/uop-kernel-script.md).
#
# Reads a UOp graph as nfcuop::graph_json writes it (stdin, or the file named) and writes the C program in render_script's line
# protocol on stdout:
#
#     kernels 3
#     vector_kernels 1
#     temporaries 1
#     arena_bytes 256
#     kernel ADD int32[4,64] [hvx]
#     ...
#     source
#     /* the C source */
#
#   --target=host|hexagon   render_c's program, or render_hexagon's (freestanding, HVX vectors)
#   --tile=N                hexagon: register tiling of vector reductions, N output rows at once (default 1: none)
#   --no-vector             hexagon: no HVX vectors
#   --c                     write only the C source (to read it)
#
# A graph the generator refuses (a libm function on Hexagon, say) or a bad option is exit status 1 with the reason on stderr.
require "optparse"
require_relative "render"

opts = { target: "host", tile: 1, vector: true, c: false }
begin
  OptionParser.new do |o|
    o.banner = "usage: uopgen.rb [--target=host|hexagon] [--tile=N] [--no-vector] [--c] [graph.json]"
    o.on("--target=T", %w[host hexagon]) { |v| opts[:target] = v }
    o.on("--tile=N", Integer) { |v| opts[:tile] = v }
    o.on("--no-vector") { opts[:vector] = false }
    o.on("--c") { opts[:c] = true }
  end.parse!(ARGV)
  graph = ARGV.empty? ? UopGen::Graph.load($stdin) : File.open(ARGV[0]) { |f| UopGen::Graph.load(f) }
  r = UopGen::Renderer.new(graph, target: opts[:target], tile: opts[:tile], vector: opts[:vector]).run
rescue OptionParser::ParseError, UopGen::RenderError, ArgumentError, KeyError, JSON::ParserError => e
  warn "uopgen: #{e.message}"
  exit 1
end
out = +""
unless opts[:c]
  out << "kernels #{r.kernels}\nvector_kernels #{r.vector_kernels}\ntemporaries #{r.temporaries}\narena_bytes #{r.arena_bytes}\n"
  r.kernel_names.each { |k| out << "kernel #{k}\n" }
  out << "source\n"
end
out << r.source
$stdout.write(out)
