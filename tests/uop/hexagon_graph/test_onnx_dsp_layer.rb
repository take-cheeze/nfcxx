#!/usr/bin/env ruby
# frozen_string_literal: true
# scripts/uopgen/targets/onnx_dsp.rb on a whole decoder layer: a tiny PLaMo 3 layer and LM head in the form
# export_q8b.py --std writes, after onnxsim's MatMulNBits fusion (fixtures/plamo_layer_tiny.onnx, made by mk_layer_fixture.py),
# and the same with --scatter (plamo_layer_tiny_scatter.onnx: the cache rows written by ScatterElements).
# Checks the lowering without a device: the kernels it picks, that every call reads only what is computed (inputs, weights,
# earlier outputs), that the KV caches are written in place as recurrent state, the output layout and program lines, and
# (with CLANG, e.g. clang-19) that every nfcxx kernel compiles for v68 HVX. The values are checked on the Q8B
# (docs/notes/uop-onnx-dsp.md): HVX qf32 does not run under qemu.
require "set"
require "tmpdir"
require_relative "../../../scripts/uopgen/targets/onnx_dsp"

OD = UopGen::OnnxDSP
OM = UopGen::OnnxModel
DG = UopGen::DSPGraph
$checks = 0

def check(cond, msg = "assertion failed")
  $checks += 1
  abort "FAIL: #{msg}" unless cond
end

[["plamo_layer_tiny.onnx", false], ["plamo_layer_tiny_scatter.onnx", true]].each do |file, scatter|
  model = OM.load(File.join(__dir__, "fixtures", file))
  g = model.graph
  ops = g.nodes.map { |n| (n.domain.empty? ? "" : "#{n.domain}::") + n.op_type }.uniq.sort
  check(ops.include?("RMSNormalization") && ops.include?("RotaryEmbedding") && ops.include?("Softmax") &&
        ops.include?("com.microsoft::MatMulNBits") && ops.include?("ArgMax"), "fixture ops #{ops.inspect}")

  cap, lines = OD.capture(model)
  names = cap.calls.map(&:name)
  kind = ->(pre) { names.count { |n| n.start_with?(pre) } }
  check(kind.("hmx_q4_") == 5, "5 int4 GEMMs (qkv, o, gate_up, down, head): #{names.inspect}")
  check(kind.("nx_rms_") == 7, "7 RMS norms (4 in the layer, q and k heads, the final): #{kind.("nx_rms_")}")
  check(kind.("nx_rope_") == 2 && kind.("nx_argmax_") == 1, "rope, argmax")
  # the scores, softmax and P @ V: one attention kernel (the scores' matmul and the softmax are not computed on their own)
  check(kind.("nx_attention_") == 1 && kind.("nx_softmax_").zero?, "#{file}: one attention kernel: #{names.inspect}")
  # the cache writes (kept * keep + new @ wsel) are matmuls with a fused epilogue; with --scatter two scatters of the block's
  # rows over indices expanded once from wslot
  epi = cap.calls.select { |c| c.name.start_with?("nx_matmul_") && c.args.size > 3 }
  check(epi.size == (scatter ? 0 : 2), "#{file}: matmuls with an epilogue (the cache writes): #{epi.map(&:name)}")
  check(kind.("nx_matmul_") == epi.size, "#{file}: no other matmul (the scores and P @ V are in the attention kernel)")
  check(kind.("nx_scatter_") == (scatter ? 2 : 0) && kind.("nx_expand_i64_") == (scatter ? 2 : 0) && kind.("nx_copy_").zero?,
        "#{file}: scatters, index expands, no cache copy: #{names.inspect}")

  # dataflow: a call reads regions that are inputs, weights or written by an earlier call
  ready = Set.new(cap.inputs) | cap.regions.each_index.select { |r| cap.regions[r].data }.to_set
  cap.calls.each_with_index do |c, i|
    c.args.each_with_index do |(r, off, n), j|
      check(off + n <= cap.regions[r].nbytes, "call #{i} #{c.name} arg #{j}: #{off}+#{n} past region #{r} (#{cap.regions[r].nbytes})")
      next if c.outs.include?(j)

      check(ready.include?(r), "call #{i} #{c.name} reads region #{r} before anything writes it")
    end
    c.outs.each { |j| ready << c.args[j][0] }
  end

  # the caches: next_past_* written into past_*'s region by its last kernel (in place), never looped back
  in_idx = g.inputs.each_with_index.to_h { |x, i| [x.name, i] }
  check(cap.state.size == 2 && cap.state.all? { |s| s[3] == 1 }, "two in-place states: #{cap.state.inspect}")
  check(cap.state.map(&:first).sort == [in_idx["past_k_0"], in_idx["past_v_0"]].sort, "state inputs #{cap.state.inspect}")
  %w[past_k_0 past_v_0].each do |nm|
    r = cap.inputs[in_idx[nm]]
    writers = cap.calls.each_index.select { |i| cap.calls[i].outs.any? { |j| cap.calls[i].args[j][0] == r } }
    readers = cap.calls.each_index.select { |i| cap.calls[i].args.each_with_index.any? { |a, j| a[0] == r && !cap.calls[i].outs.include?(j) } }
    check(writers.size == 1, "#{nm}: one kernel writes it (#{writers.inspect})")
    check(cap.calls[writers[0]].name.start_with?(scatter ? "nx_scatter_" : "nx_matmul_"), "#{file} #{nm}: the cache write's kernel")
  end

  # outputs back to back: token ids (float), then the caches' slices (the caller reads them from the inputs)
  out_bytes = g.outputs.sum { |y| y.dims.reduce(1, :*) * 4 }
  check(cap.output[2] == out_bytes && cap.output[1].zero?, "output view #{cap.output.inspect}, #{out_bytes} bytes")
  check(lines.include?("output_bytes #{out_bytes}"), "output_bytes line")
  check(lines.grep(/^output 1 /).size == g.outputs.size, "an output line per output")
  check(lines.include?("input #{in_idx["position_ids"]} 7 64 #{in_idx["position_ids"]}"), "int64 position_ids input line")
  check(lines.grep(/^state /).sort == ["state 1 #{in_idx["past_k_0"]}", "state 2 #{in_idx["past_v_0"]}"].sort, lines.grep(/^state /).inspect)

  # threaded kernels take their core id after the buffers
  cap.calls.select { |c| c.nthreads.to_i.positive? && c.name.start_with?("nx_") }.each do |c|
    check(DG.core_param(c.src, c.args.size) == c.args.size && c.src.include?("const int core"), "#{c.name}: core id parameter")
  end
  check(cap.calls.any? { |c| c.name.start_with?("nx_") && c.nthreads.to_i.positive? }, "some nfcxx kernels run on the pool")
  if scatter
    check(lines.include?("input #{in_idx["wslot"]} 7 64 #{in_idx["wslot"]}"), "int64 wslot input line")
    check(!in_idx.key?("wsel") && !in_idx.key?("wmask"), "no wsel / wmask inputs")
  end

  # every nfcxx kernel compiles for v68 HVX (the int4 GEMM's header needs the SDK's HMX headers: tests/uop/hmx)
  if (cc = ENV["CLANG"])
    Dir.mktmpdir do |d|
      cap.calls.map(&:src).uniq.select { |s| s.include?("void nx_") }.each_with_index do |src, i|
        f = File.join(d, "k#{i}.c")
        File.write(f, DG.body(src))
        ok = system(cc, "--target=hexagon", "-mcpu=hexagonv68", "-mhvx=v68", "-mhvx-length=128b", "-O2", "-ffreestanding", "-Werror",
                    "-Wno-unused-function", "-c", f, "-o", File.join(d, "k#{i}.o"))
        check(ok, "kernel #{src[/void (nx_\w+)/, 1]} compiles with #{cc}")
      end
    end
  end
end

# attention fusion: Softmax(q @ k * scale + mask) @ v is one nx_attention kernel when v is a key / value head's ([g, 1, n, d]);
# with v per query head it falls back to the scores' matmul (with its epilogue), the softmax and the P @ V matmul
attn_model = lambda do |v_heads|
  f = OM::FLOAT
  nodes = [OM::Node.new("MatMul", "", "qk", %w[q kt], ["s0"], {}), OM::Node.new("Mul", "", "sc", %w[s0 scale], ["s1"], {}),
           OM::Node.new("Add", "", "mk", %w[s1 mask], ["s2"], {}), OM::Node.new("Softmax", "", "sm", ["s2"], ["p"], { "axis" => -1 }),
           OM::Node.new("MatMul", "", "pv", %w[p v], ["y"], {})]
  inits = { "scale" => OM::Tensor.new("scale", f, [], [0.125].pack("e")) }
  ins = [OM::Value.new("q", f, [2, 3, 8, 64]), OM::Value.new("kt", f, [2, 1, 64, 128]), OM::Value.new("mask", f, [8, 128]),
         OM::Value.new("v", f, [2, v_heads, 128, 64])]
  OM::Model.new(9, { "" => 23 }, OM::Graph.new("attn", nodes, inits, ins, [OM::Value.new("y", f, [2, 3, 8, 64])], {}))
end
fused = OD.capture(attn_model.call(1))[0].calls.map(&:name)
check(fused.size == 1 && fused[0].start_with?("nx_attention_2x24x128x64"), "fused attention: #{fused.inspect}")
fused_call = OD.capture(attn_model.call(1))[0].calls[0]
check(fused_call.args.size == 6 && fused_call.outs == [0, 5], "attention writes its output and its score scratch: #{fused_call.outs.inspect}")
back = OD.capture(attn_model.call(3))[0].calls.map(&:name)
check(back.size == 3 && back[0].start_with?("nx_matmul_") && back[1].start_with?("nx_softmax_") && back[2].start_with?("nx_matmul_"),
      "attention fallback for per-query-head values: #{back.inspect}")

# an int8 table with a scale per row, read by Gather (the --loop embedding): its codes and scales are weight regions, made
# when the blob is written
tab_q, tab_s = Random.new(4).bytes(16 * 128), (0...16).map { |i| 0.01 * (i + 1) }.pack("e*")
gm = OM::Model.new(9, { "" => 23 }, OM::Graph.new("g", [
  OM::Node.new("DequantizeLinear", "", "dq", %w[tq ts], ["tab"], { "axis" => 0 }),
  OM::Node.new("Gather", "", "ga", %w[tab ids], ["y"], { "axis" => 0 })
], { "tq" => OM::Tensor.new("tq", OM::INT8, [16, 128], tab_q), "ts" => OM::Tensor.new("ts", OM::FLOAT, [16], tab_s) },
  [OM::Value.new("ids", OM::INT64, [8])], [OM::Value.new("y", OM::FLOAT, [8, 128])], {}))
gcap = OD.capture(gm)[0]
gw = gcap.regions.select(&:data)
check(gw.map(&:bytes) == [tab_q, tab_s] && gw.all? { |r| r.nbytes == r.bytes.bytesize }, "Gather's int8 table and scales as weight regions")

# the refusals name the op
bad = OM::Model.new(9, { "" => 23 }, OM::Graph.new("g", [OM::Node.new("Erf", "", "e", ["x"], ["y"], {})], {},
                                                    [OM::Value.new("x", OM::FLOAT, [8, 128])], [OM::Value.new("y", OM::FLOAT, [8, 128])], {}))
begin
  OD.capture(bad)
  check(false, "Erf should be refused")
rescue OD::Error => e
  check(e.message.include?("Erf"), "refusal names the op: #{e.message}")
end

puts "test_onnx_dsp_layer: #{$checks} checks passed#{ENV["CLANG"] ? "" : " (set CLANG to compile the kernels)"}"
