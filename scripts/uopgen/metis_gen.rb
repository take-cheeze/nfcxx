#!/usr/bin/env ruby
# frozen_string_literal: true
# metis_gen: an int8 CNN graph (mtg/export_rb.py's graph.json + graph.bin) -> a Metis program (docs/notes/uop-metis-gen.md).
#
#     ruby scripts/uopgen/metis_gen.rb MODEL.onnx OUT_DIR ...     a quantized ONNX model (metis_onnx.rb); no Python
#     ruby scripts/uopgen/metis_gen.rb GRAPH_DIR [OUT_DIR] [--bb=8] [--half=4] [--b28=4] [--lower=k=v,...] [--fallbacks] [--compare]
#
# Writes into OUT_DIR (default GRAPH_DIR):
#   mir.json + mir.bin        the lowered IR (what the runtime needs to pack inputs and read outputs, and the oracle)
#   net_src.py                the AxScript program (compile it with the constants as its namespace)
#   io.json                   from an ONNX model: the scale of the input and of each output (real = scale * stored), and 0..255 or int8
#   consts.json + consts.bin  the program's named constant tensors (W_*, M_*, B_*, L_*, ...)
# --fallbacks: also net_src.1.py, net_src.2.py, ...: the programs to try in turn when one overflows L1 (mtg's build():
# the 28..55 px batch B28 halved down to 1, then every segment batch capped at BB/2, BB/4, ... 1; same constants).
# --axm=FILE: also the model itself, from our own task stream (metis_stream.rb) instead of net_src.py: needs the SDK's C compiler
# (--axkernelcc=PATH) and nothing else of it. --l2=MB (7.5): the constants that are loaded most often stay in the card's L2, up to
# this much for each core the model runs on. The runtime does not load more than about 8 MB; 0 leaves L2 to other models.
# --compare: also compare them with the Python generator's files in GRAPH_DIR (py_mir, py_src.py, py_consts), exit 1 on a
# difference. --lower takes mtg's LOWER syntax (mvm_bias=0,res_snap_tol=0.05).
require "optparse"
require_relative "targets/metis_onnx"
require_relative "targets/metis_stream"

M = UopGen::MetisGen

module MetisCompare
  module_function

  def diff(a, b, path, out)
    return if out.size >= 20
    if a.is_a?(M::ND) || b.is_a?(M::ND)
      unless a.is_a?(M::ND) && b.is_a?(M::ND) && a.dtype == b.dtype && a.shape == b.shape
        out << "#{path}: #{a.inspect} vs #{b.inspect}"
        return
      end
      return if a.data == b.data
      i = a.data.each_index.find { |j| !same_num(a.data[j], b.data[j]) }
      out << "#{path}: #{a.dtype}#{a.shape} differ at #{i}: #{a.data[i]} vs #{b.data[i]}" if i
    elsif a.is_a?(M::LUT) || b.is_a?(M::LUT)
      a.is_a?(M::LUT) && b.is_a?(M::LUT) ? diff(a.table, b.table, path, out) : out << "#{path}: #{a.class} vs #{b.class}"
    elsif a.is_a?(Hash) && b.is_a?(Hash)
      (a.keys | b.keys).each do |k|
        out << "#{path}.#{k}: only in #{a.key?(k) ? "ruby" : "python"}" unless a.key?(k) && b.key?(k)
        diff(a[k], b[k], "#{path}.#{k}", out) if a.key?(k) && b.key?(k)
      end
    elsif a.is_a?(Array) && b.is_a?(Array)
      return out << "#{path}: length #{a.size} vs #{b.size}" if a.size != b.size
      a.each_index { |i| diff(a[i], b[i], "#{path}[#{i}]", out) }
    elsif a.class != b.class || !same_num(a, b)
      out << "#{path}: #{a.inspect} (#{a.class}) vs #{b.inspect} (#{b.class})"
    end
  end

  def same_num(x, y) = x == y || (x.is_a?(Float) && y.is_a?(Float) && x.nan? && y.nan?)

  def load(dir, name)
    r = M::BlobReader.new(dir, name)
    r.decode(r.doc.reject { |k, _| k == "tensors" })
  end

  def run(dir, out_dir)
    errs = []
    { "mir" => "py_mir", "consts" => "py_consts" }.each do |rb, py|
      d = []
      diff(load(out_dir, rb), load(dir, py), rb, d)
      errs.concat(d)
    end
    a = File.read(File.join(out_dir, "net_src.py"))
    b = File.read(File.join(dir, "py_src.py"))
    if a != b
      la = a.lines
      lb = b.lines
      i = la.each_index.find { |j| la[j] != lb[j] } || [la.size, lb.size].min
      errs << "net_src.py line #{i + 1}:\n  ruby:   #{la[i]&.chomp}\n  python: #{lb[i]&.chomp}"
    end
    errs
  end
end

opts = { bb: 8, half: 4, b28: 4, lower: "", compare: false, fallbacks: false, axkernelcc: "axkernelcc", l2: 7.5 }
OptionParser.new do |o|
  o.banner = "usage: metis_gen.rb GRAPH_DIR [OUT_DIR] [--bb=N] [--half=N] [--lower=k=v,...] [--compare]"
  o.on("--bb=N", Integer) { |v| opts[:bb] = v }
  o.on("--half=N", Integer) { |v| opts[:half] = v }
  o.on("--b28=N", Integer) { |v| opts[:b28] = v }
  o.on("--fallbacks") { opts[:fallbacks] = true }
  o.on("--lower=S") { |v| opts[:lower] = v }
  o.on("--axm=FILE") { |v| opts[:axm] = v }
  o.on("--axkernelcc=PATH") { |v| opts[:axkernelcc] = v }
  o.on("--l2=MB", Float) { |v| opts[:l2] = v }
  o.on("--compare") { opts[:compare] = true }
end.parse!(ARGV)
onnx = ARGV[0]&.end_with?(".onnx")
abort "usage: metis_gen.rb GRAPH_DIR [OUT_DIR] ... or MODEL.onnx OUT_DIR ..." if ARGV.empty? || (onnx && (ARGV.size < 2 || opts[:compare]))
dir = ARGV[0]
out = ARGV[1] || dir
begin
  t0 = Process.clock_gettime(Process::CLOCK_MONOTONIC)
  g, io = onnx ? UopGen::MetisOnnx.import(dir).to_a : M::Graph.load(dir)
  ir = M::Lower.lower(g, M::Lower.parse_opts(opts[:lower]))
  cache = {}
  em = M::Emitter.new(ir, opts[:bb], { "b28" => opts[:b28] }, cache)
  script = ir.ops.none? { |op| %w[qadd qmul].include?(op.kind) } # only the task stream has these
  src = em.source(opts[:bb], opts[:half]) if script
  Dir.mkdir(out) unless Dir.exist?(out)
  ir.save(out)
  File.write(File.join(out, "io.json"), JSON.pretty_generate(io.transform_values { |s, t| { "scale" => s, "dtype" => t } })) if io
  if script
    File.write(File.join(out, "net_src.py"), src)
    em.save_consts(out)
  elsif opts[:axm].nil?
    warn "metis_gen: no AxScript program for sums with scales: --axm writes the model"
  end
  tries = [] # [b28, the most images a segment takes]
  b = opts[:b28]
  tries << [b /= 2, opts[:bb]] while b > 1
  cap = opts[:bb]
  tries << [1, cap /= 2] while cap > 1
  if opts[:fallbacks] && script
    tries.each_with_index do |(b28, c), k|
      e = M::Emitter.new(ir, c, { "b28" => b28 }, cache)
      File.write(File.join(out, "net_src.#{k + 1}.py"), "# B28 #{b28}, segment batches <= #{c}\n" + e.source(opts[:bb], opts[:half]))
    end
  end
  if opts[:axm]
    b28, c = opts[:b28], opts[:bb]
    begin
      se = M::StreamEmitter.new(ir, c, { "b28" => b28 }, cache)
      k = se.write(opts[:axm], opts[:axkernelcc], opts[:bb], opts[:half], l2: (opts[:l2] * 2**20).to_i)
    rescue M::StreamEmitter::Overflow => e
      raise if tries.empty?
      warn "#{e.message}: trying B28 #{tries[0][0]}, segment batches <= #{tries[0][1]}"
      b28, c = tries.shift
      retry
    end
    warn format("%s: segments %s, %d tasks, L1 %d KB, %.1f MB of constants, %.1f MB in L2", opts[:axm], se.segs.map(&:last).inspect, k.tasks.size,
                k.l1 / 1024, k.sizes[:ddr_constant] / 1e6, se.l2.bytesize / 1e6)
  end
  dt = Process.clock_gettime(Process::CLOCK_MONOTONIC) - t0
  ir.notes.each { |n| warn "note: #{n}" }
  program = format(", %d segments %s, %d constants", em.segs.size, em.segs.map { |s| s[1] }.inspect, em.ns.size) if script
  warn format("metis_gen: %d nodes -> %d ops%s (%.1f s)", g.nodes.size, ir.ops.size, program, dt)
rescue M::Error, UopGen::OnnxModel::Error, UopGen::Expr::Error, KeyError, JSON::ParserError, Errno::ENOENT => e
  warn "metis_gen: #{e.message}"
  exit 1
end
if opts[:compare]
  errs = MetisCompare.run(dir, out)
  if errs.empty?
    warn "metis_gen: identical to the Python generator (IR, program, constants)"
  else
    errs.each { |e| warn "DIFF #{e}" }
    exit 1
  end
end
