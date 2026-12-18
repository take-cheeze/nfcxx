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
#   --prefetch              hexagon: l2fetch the data each vector loop nest streams, one outer iteration ahead (a hint: no value changes)
#   --overlap=dma           hexagon: double-buffer the data each vector loop nest streams, copying the next outer iteration's while
#                           this one computes (nfc_dma_start / nfc_dma_wait: a memcpy off a device, so the values are checked anywhere)
#   --dma=shim|udma         hexagon: what nfc_dma_start / nfc_dma_wait are; shim (the default) copies at the start, udma (implies
#                           --overlap=dma) fills descriptors for the v68+ user DMA engine (dmstart / dmlink / dmwait), or for a model
#                           of it off Hexagon and with -DNFC_UDMA_MODEL (qemu-hexagon cannot run the instructions)
#   --vtcm[=MIN_BYTES]      hexagon (implies --overlap=dma): copy each operand that every outer iteration reads whole by vector loads
#                           (B of a matmul), if at least MIN_BYTES (default 262144), into VTCM once before the loops; the VTCM is
#                           the caller's (nfcuop_set_vtcm), and -DNFC_VTCM_TEST binds a static array instead. In a reduction whose
#                           staged operand's rows move along a reduced axis (B along k), the rows are staged in chunks of about
#                           --vtcm-chunk=BYTES (default 262144), two at a time: the next chunk is copied while the loops compute on
#                           this one, and an operand larger than the VTCM is staged all the same
#   --auto                  hexagon: choose per kernel: a reduction (a matmul) gets --overlap=dma, the rest --prefetch, and operands
#                           are staged as with --vtcm (its MIN_BYTES if given); --dma picks the engine as before
#   --describe-target=hexagon   instead of a graph: the vector forms of targets/hvx.rb with cases to check them by, and a C program that
#                           computes them (see describe below)
#   --fusion-policy=P       host: which node used more than once is stored and which is recomputed in each consumer's loop nest
#                           (docs/notes/uop-mlgo.md): materialize (the default: store them all), inline-all, or the JSON file that
#                           scripts/uopgen/mlgo_train.rb writes (a learned policy, after arXiv 2612.27620)
#   --schedule-policy=P     hexagon: per kernel that can run in vectors, one of plain, tile2, prefetch, dma, scalar (hexagon_schedule.rb):
#                           P is one of those (every kernel), auto (--auto's rule), or a trained .onnx model (docs/notes/uop-decide.md)
#   --[no-]canonical-nan    host: every float operation returns the NaN 0x7fc00000 for a NaN (no operand-order or recomputation dependence
#                           in the bits of a NaN); the default is on with a --fusion-policy other than materialize, off otherwise
#   --c                     write only the C source (to read it)
#   --validate              check the program against the scalar one before writing it (scripts/uopgen/validate.rb,
#                           docs/notes/uop-validate.md): exit status 1, with the reasons on stderr, when it fails
#   --trace=FILE            with --validate: write the instance traces for the Lean checker (lean/NfcxxIR/Poly.lean) to FILE
#
# A graph the generator refuses (a libm function on Hexagon, say) or a bad option is exit status 1 with the reason on stderr.
require "optparse"
require_relative "render"

# The forms of the HVX table, for tests/uop/test_hexagon.cpp (target_forms):
#
#     forms 18
#     form ADD int32 int32,int32 nfc_vadd(%0, %1)
#     arg <lanes of operand 0>          (one line per operand: int32 values, -1/0 for a mask)
#     arg <lanes of operand 1>
#     want <lanes>                      (sem on each lane)
#     ...
#     source
#     /* a program with no inputs and one int32 output: every form's lanes, in order, computed by the form's C */
def describe
  forms = UopGen::HVX::FORMS
  lit = ->(v) { v == -2**31 ? "(-2147483647 - 1)" : v.to_s }
  head = +"forms #{forms.size}\n"
  data = +""
  body = +""
  off = 0
  forms.each_with_index do |f, i|
    args = UopGen::HVX.cases(f)
    want = args.transpose.map { |lane| f.sem.call(*lane) }
    head << "form #{f.op} #{f.out} #{f.ins.join(",")} #{f.c}\n"
    args.each { |a| head << "arg #{a.join(" ")}\n" }
    head << "want #{want.join(" ")}\n"
    args.each_with_index { |a, k| data << "static const int32_t f#{i}_#{k}[#{a.size}] = {#{a.map(&lit).join(", ")}};\n" }
    ops = args.each_index.map { |k| "nfc_vld(&f#{i}_#{k}[c])" }
    body << "  for (int32_t c = 0; c < #{want.size}; c += #{UopGen::K_LANES}) nfc_vst(&o0[#{off} + c], #{UopGen::HVX.render(f, ops)});\n"
    off += want.size
  end
  src = +"/* generated by scripts/uopgen --describe-target=hexagon: the #{forms.size} forms of targets/hvx.rb */\n"
  src << UopGen::HEX_PRELUDE << UopGen::HVX::PRELUDE << "\n" << data
  src << "int nfcuop_run(const void* const* in, void* const* out) {\n  (void)in;\n  int32_t* o0 = (int32_t*)out[0];\n" << body << "  return 0;\n}\n"
  $stdout.write(head + "source\n" + src)
end

opts = { target: "host", tile: 1, vector: true, c: false, prefetch: false, dma: false, udma: false, vtcm: nil, auto: false,
         vtcm_chunk: UopGen::Renderer::STAGE_CHUNK, validate: false, trace: nil, fusion: UopGen::MLGO::Materialize }
begin
  OptionParser.new do |o|
    o.banner = "usage: uopgen.rb [--target=host|hexagon] [--tile=N] [--no-vector] [--prefetch] [--overlap=dma] [--dma=shim|udma] [--vtcm[=MIN_BYTES]] [--auto] [--vtcm-chunk=BYTES] [--fusion-policy=materialize|inline-all|FILE] [--schedule-policy=P] [--[no-]canonical-nan] [--c] [--validate [--trace=FILE]] [--describe-target=hexagon] [graph.json]"
    o.on("--target=T", %w[host hexagon]) { |v| opts[:target] = v }
    o.on("--tile=N", Integer) { |v| opts[:tile] = v }
    o.on("--no-vector") { opts[:vector] = false }
    o.on("--prefetch") { opts[:prefetch] = true }
    o.on("--overlap=KIND", %w[dma]) { opts[:dma] = true }
    o.on("--dma=ENGINE", %w[shim udma]) { |v| opts[:udma] = v == "udma" }
    o.on("--vtcm[=MIN_BYTES]", Integer) { |v| opts[:vtcm] = v || 262_144 }
    o.on("--auto") { opts[:auto] = true }
    o.on("--vtcm-chunk=BYTES", Integer) { |v| opts[:vtcm_chunk] = v }
    o.on("--describe-target=T", %w[hexagon]) { opts[:describe] = true }
    o.on("--fusion-policy=P") { |v| opts[:fusion] = UopGen::MLGO.load_policy(v) }
    o.on("--schedule-policy=P") { |v| opts[:schedule] = UopGen::HexSchedule.load_policy(v) }
    o.on("--[no-]canonical-nan") { |v| opts[:canon_nan] = v }
    o.on("--c") { opts[:c] = true }
    o.on("--validate") { opts[:validate] = true }
    o.on("--trace=FILE") { |v| opts[:trace] = v }
  end.parse!(ARGV)
  if opts[:describe]
    describe
    exit 0
  end
  graph = ARGV.empty? ? UopGen::Graph.load($stdin) : File.open(ARGV[0]) { |f| UopGen::Graph.load(f) }
  ropts = { tile: opts[:tile], vector: opts[:vector], prefetch: opts[:prefetch], dma: opts[:dma], udma: opts[:udma], vtcm: opts[:vtcm],
            auto: opts[:auto], vtcm_chunk: opts[:vtcm_chunk], fusion: opts[:fusion], canon_nan: opts[:canon_nan], schedule: opts[:schedule] }
  r = UopGen::Renderer.new(graph, target: opts[:target], **ropts).run
  if opts[:validate]
    require_relative "validate"
    rep = UopGen::Validate.check(graph, target: opts[:target], opts: ropts, source: r.source)
    File.write(opts[:trace], UopGen::Validate.trace(rep)) if opts[:trace]
    unless rep.ok
      warn "uopgen: the program fails validation (docs/notes/uop-validate.md):\n#{rep}"
      exit 1
    end
  end
rescue OptionParser::ParseError, UopGen::RenderError, Errno::ENOENT, ArgumentError, KeyError, JSON::ParserError => e
  warn "uopgen: #{e.message}"
  exit 1
rescue StandardError => e
  raise unless defined?(UopGen::Validate::Unsupported) && e.is_a?(UopGen::Validate::Unsupported)
  warn "uopgen: --validate cannot read the program: #{e.message}"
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
