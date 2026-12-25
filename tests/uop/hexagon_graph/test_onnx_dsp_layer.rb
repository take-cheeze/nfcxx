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
  check(kind.("nx_rope_") == 2 && kind.("nx_topk1_") == 1 && kind.("nx_argmax_").zero?, "rope, argmax from the fp16 logits: #{names.inspect}")
  # the scores, softmax and P @ V: one attention kernel (the scores' matmul and the softmax are not computed on their own)
  check(kind.("nx_attention_") == 1 && kind.("nx_softmax_").zero?, "#{file}: one attention kernel: #{names.inspect}")
  # the cache writes (kept * keep + new @ wsel) are matmuls with a fused epilogue; with --scatter two scatters of the block's
  # rows at wslot's slots (whole runs copied, no index per element)
  epi = cap.calls.select { |c| c.name.start_with?("nx_matmul_") && c.args.size > 3 }
  check(epi.size == (scatter ? 0 : 2), "#{file}: matmuls with an epilogue (the cache writes): #{epi.map(&:name)}")
  check(kind.("nx_matmul_") == epi.size, "#{file}: no other matmul (the scores and P @ V are in the attention kernel)")
  check(kind.("nx_scatter_slots_") == (scatter ? 2 : 0) && kind.("nx_scatter_") == (scatter ? 2 : 0) && kind.("nx_expand_").zero? &&
        kind.("nx_copy_").zero?, "#{file}: slot scatters, no index expands, no cache copy: #{names.inspect}")
  # gate * sigmoid(gate) * up: one kernel from the gate|up GEMM's fp16 product to the down GEMM's fp16 input
  gu = names.index { |n| n.start_with?("hmx_q4_8x256x1024") }
  check(names[gu + 1].start_with?("nx_ewh_8x512_") && names[gu + 2].start_with?("hmx_q4_8x512x256"), "#{file}: SiLU * up in fp16: #{names.inspect}")
  check(cap.calls[gu + 1].args[1] == cap.calls[gu].args[0] && cap.calls[gu + 1].args[0] == cap.calls[gu + 2].args[1], "#{file}: no copies around it")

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

# a long cache (several sequences): a tile is one mask row's query heads over the blocks that row leaves open
OPS = UopGen::OnnxDSPOps
at_src = ->(m, mr, n) { OPS.attention(4, m, mr, 128, n, 128, 0.1)[1] }
check(OPS.attention_by_row(192, 32, 2048) == 6 && at_src.(192, 32, 2048).include?("int bl[64]"), "2048 keys: tiles by mask row")
check(OPS.attention_scratch(4, 192, 32, 2048) == 4 * 6 * 2048, "its scores: 6 heads a thread")
[[48, 8, 256], [192, 192, 2048], [320, 32, 2048], [192, 5, 2048]].each do |m, mr, n|
  check(OPS.attention_by_row(m, mr, n).nil? && !at_src.(m, mr, n).include?("int bl["), "#{m} rows, mask #{mr}, #{n} keys: tiles of 4 rows")
  check(OPS.attention_scratch(4, m, mr, n) == 4 * 4 * n, "their scores")
end
if (cc = ENV["CLANG"])
  Dir.mktmpdir do |d|
    [[192, 32, 2048], [64, 32, 512], [96, 16, 1024 + 96]].each do |m, mr, n|
      File.write(f = File.join(d, "at.c"), DG.body(at_src.(m, mr, n)))
      check(system(cc, "--target=hexagon", "-mcpu=hexagonv68", "-mhvx=v68", "-mhvx-length=128b", "-O2", "-ffreestanding", "-Werror",
                   "-Wno-unused-function", "-c", f, "-o", "#{f}.o"), "attention #{m}x#{mr}x#{n} compiles with #{cc}")
    end
  end
end

# the fp16 path only when every reader takes it: a Split's part or the product read by anything else is float32 as before
mm_node = ->(x, y, k, n) { OM::Node.new("MatMulNBits", "com.microsoft", y, [x, "#{y}_w", "#{y}_s"], [y], { "K" => k, "N" => n, "bits" => 4, "block_size" => 128 }) }
mm_init = lambda do |y, k, n|
  { "#{y}_w" => OM::Tensor.new("#{y}_w", OM::UINT8, [n, k / 128, 64], "\x88".b * (n * k / 2)),
    "#{y}_s" => OM::Tensor.new("#{y}_s", OM::FLOAT, [n * k / 128], ([1.0] * (n * k / 128)).pack("e*")) }
end
gated = lambda do |extra, outs|
  nodes = [mm_node.("x", "gu", 128, 256), OM::Node.new("Split", "", "sp", %w[gu sizes], %w[gate up], { "axis" => -1 }),
           OM::Node.new("Sigmoid", "", "sg", ["gate"], ["s"], {}), OM::Node.new("Mul", "", "m0", %w[gate s], ["a0"], {}),
           OM::Node.new("Mul", "", "m1", %w[a0 up], ["a"], {}), mm_node.("a", "d", 128, 128), *extra]
  inits = { "sizes" => OM::Tensor.new("sizes", OM::INT64, [2], [128, 128].pack("q<*")) }.merge(mm_init.("gu", 128, 256), mm_init.("d", 128, 128))
  OD.capture(OM::Model.new(9, { "" => 23 }, OM::Graph.new("gated", nodes, inits, [OM::Value.new("x", OM::FLOAT, [8, 128])],
                                                          outs.map { |o| OM::Value.new(o, OM::FLOAT, [8, 128]) }, {})))[0]
end
kinds = ->(cap) { cap.calls.map { |c| c.name[/\A(nx_[a-z]+|hmx_q4|E)/] } }
check(kinds.(gated.([], ["d"])) == %w[E hmx_q4 nx_ewh hmx_q4 E], "gated product in fp16: #{kinds.(gated.([], ["d"]))}")
check(gated.([], ["d"]).calls[2].src.include?("* 256 + 128"), "the second part is read at its offset in the product's rows")
[[[], %w[d up]], [[OM::Node.new("Softmax", "", "sm", ["gate"], ["z"], { "axis" => -1 })], %w[d z]],
 [[OM::Node.new("Neg", "", "ng", ["a"], ["z"], {})], %w[d z]]].each do |extra, outs|
  k = kinds.(gated.(extra, outs))
  check(k.none?("nx_ewh") && k.include?("nx_ew") && k.count("nx_split") == 2, "#{outs}: float32 path: #{k.inspect}")
end

# slot scatters only for an index that varies along the scatter's axis alone; other indices take the general kernel
scat = lambda do |axis, extra = [], outs = ["y"]|
  dims = { "x" => [2, 32, 64], "u" => [2, 8, 64] }
  r = axis == 1 ? [1, 8, 1] : [2, 1, 1]
  nodes = [OM::Node.new("Reshape", "", "r", %w[i rs], ["i3"], {}), OM::Node.new("Expand", "", "e", %w[i3 es], ["ix"], {}),
           OM::Node.new("ScatterElements", "", "s", %w[x ix u], ["y"], { "axis" => 1 }), *extra]
  inits = { "rs" => OM::Tensor.new("rs", OM::INT64, [3], r.pack("q<*")), "es" => OM::Tensor.new("es", OM::INT64, [3], [2, 8, 64].pack("q<*")) }
  ins = [OM::Value.new("i", OM::INT64, [r.reduce(:*)]), *dims.map { |n, d| OM::Value.new(n, OM::FLOAT, d) }]
  ty = { "y" => [OM::FLOAT, [2, 32, 64]], "ix" => [OM::INT64, [2, 8, 64]] }
  kinds.(OD.capture(OM::Model.new(9, { "" => 23 }, OM::Graph.new("scat", nodes, inits, ins, outs.map { |o| OM::Value.new(o, *ty[o]) }, {})))[0])
end
sc_names = scat.(1)
check(sc_names == %w[nx_copy nx_scatter], "slot scatter: #{sc_names}")
check(scat.(0) == %w[nx_copy nx_expand nx_scatter], "an index along another axis is expanded: #{scat.(0)}")
check(scat.(1, [], %w[y ix]).include?("nx_expand"), "an index that is an output too is expanded")

# kv16: the caches a scatter updates in place and the fused attention reads hold fp16 in that kernel's layout; a cache that
# anything else reads, or that is not written in place at slots, is refused instead of being read in the wrong layout
cached = lambda do |slots: 512, kv16: true, extra: [], outs: []|
  f = OM::FLOAT
  nodes = [OM::Node.new("Transpose", "", "t", ["k"], ["kt"], { "perm" => [0, 2, 1] }),
           OM::Node.new("Reshape", "", "r1", %w[slot r1s], ["i1"], {}), OM::Node.new("Expand", "", "e1", %w[i1 e1s], ["ik"], {}),
           OM::Node.new("Reshape", "", "r2", %w[slot r2s], ["i2"], {}), OM::Node.new("Expand", "", "e2", %w[i2 e2s], ["iv"], {}),
           OM::Node.new("ScatterElements", "", "sk", %w[past_k ik kt], ["next_past_k"], { "axis" => 2 }),
           OM::Node.new("ScatterElements", "", "sv", %w[past_v iv v], ["next_past_v"], { "axis" => 1 }),
           OM::Node.new("Unsqueeze", "", "uk", %w[next_past_k ax1], ["k4"], {}), OM::Node.new("Unsqueeze", "", "uv", %w[next_past_v ax1], ["v4"], {}),
           OM::Node.new("MatMul", "", "qk", %w[q k4], ["s0"], {}), OM::Node.new("Mul", "", "sc", %w[s0 scale], ["s1"], {}),
           OM::Node.new("Add", "", "mk", %w[s1 mask], ["s2"], {}), OM::Node.new("Softmax", "", "sm", ["s2"], ["p"], { "axis" => -1 }),
           OM::Node.new("MatMul", "", "pv", %w[p v4], ["y"], {}), *extra]
  i64 = ->(n, x) { [n, OM::Tensor.new(n, OM::INT64, [x.size], x.pack("q<*"))] }
  inits = [["scale", OM::Tensor.new("scale", f, [], [0.125].pack("e"))], i64.("ax1", [1]), i64.("r1s", [1, 1, 8]), i64.("e1s", [2, 64, 8]),
           i64.("r2s", [1, 8, 1]), i64.("e2s", [2, 8, 64])].to_h
  ins = [OM::Value.new("q", f, [2, 3, 8, 64]), OM::Value.new("k", f, [2, 8, 64]), OM::Value.new("v", f, [2, 8, 64]), OM::Value.new("mask", f, [8, slots]),
         OM::Value.new("slot", OM::INT64, [8]), OM::Value.new("past_k", f, [2, 64, slots]), OM::Value.new("past_v", f, [2, slots, 64])]
  gouts = [OM::Value.new("y", f, [2, 3, 8, 64]), OM::Value.new("next_past_k", f, [2, 64, slots]), OM::Value.new("next_past_v", f, [2, slots, 64]), *outs]
  OD.capture(OM::Model.new(9, { "" => 23 }, OM::Graph.new("cached", nodes, inits, ins, gouts, {})), kv16: kv16)
end
kv, kv_lines = cached.()
kv_names = kv.calls.map { |c| c.name[/\Anx_(?:kv16_)?[a-z]+(?:_kv16)?/] }
check(kv_names.sort == %w[nx_attention_kv16 nx_kv16_keys nx_kv16_values], "fp16 caches: #{kv.calls.map(&:name)}")
check(kv_lines.grep(/\Astate/).size == 2, "both caches are states updated in place: #{kv_lines.grep(/\Astate/)}")
check(cached.(kv16: false)[0].calls.none? { |c| c.name.include?("kv16") }, "float32 caches unless asked for")
refused = lambda do |what, **kw|
  cached.(**kw)
  check(false, "#{what}: not refused")
rescue OD::Error, OPS::Error => e
  check(e.message.include?("fp16 cache"), "#{what}: #{e.message}")
end
refused.("a cache too short for the kernel", slots: 256)
refused.("a cache another node reads", extra: [OM::Node.new("Neg", "", "n", ["next_past_v"], ["z"], {})], outs: [OM::Value.new("z", OM::FLOAT, [2, 512, 64])])
check(kv.calls.none? { |c| c.src.include?("hvx-ieee-fp") && !c.name.include?("attention_kv16") }, "IEEE float code in the one kernel that needs it")

# two GEMMs over the same weights store them once
twice = OD.capture(OM::Model.new(9, { "" => 23 }, OM::Graph.new("twice", [mm_node.("x", "d", 128, 128),
  OM::Node.new("MatMulNBits", "com.microsoft", "d2", %w[d d_w d_s], ["d2"], mm_node.("x", "d", 128, 128).attrs)], mm_init.("d", 128, 128),
  [OM::Value.new("x", OM::FLOAT, [8, 128])], [OM::Value.new("d2", OM::FLOAT, [8, 128])], {})))[0]
gemms = twice.calls.select { |c| c.name.start_with?("hmx_q4") }
check(gemms.size == 2 && gemms[0].args[2..] == gemms[1].args[2..], "shared GEMM weights: #{gemms.map { |c| c.args[2..] }}")

# TopK: the indices only, from a GEMM's fp16 product without a conversion; Concat of the leading axis into one region
topk = lambda do |outs|
  nodes = [mm_node.("x", "a", 128, 128), OM::Node.new("Concat", "", "c", %w[x a], ["xa"], { "axis" => 0 }), mm_node.("xa", "lg", 128, 512),
           OM::Node.new("TopK", "", "t", %w[lg k], %w[v ids], { "axis" => -1 }), OM::Node.new("Cast", "", "f", ["ids"], ["o"], { "to" => OM::FLOAT })]
  inits = { "k" => OM::Tensor.new("k", OM::INT64, [1], [4].pack("q<")) }.merge(mm_init.("a", 128, 128), mm_init.("lg", 128, 512))
  OD.capture(OM::Model.new(9, { "" => 23 }, OM::Graph.new("topk", nodes, inits, [OM::Value.new("x", OM::FLOAT, [8, 128])],
                                                          outs.map { |o| OM::Value.new(o, OM::FLOAT, [16, 4]) }, {})))[0]
end
tk = topk.(["o"])
check(kinds.(tk) == %w[E hmx_q4 E nx_concat nx_concat E hmx_q4 nx_topk nx_cast], "draft rows, one LM head GEMM, TopK: #{kinds.(tk)}")
cc = tk.calls.select { |c| c.name.start_with?("nx_concat") }.map { |c| c.args[0] }
check(cc[0][0] == cc[1][0] && cc.map { |a| a[1] } == [0, 8 * 128 * 4], "Concat's parts back to back: #{cc.inspect}")
begin
  topk.(%w[o v])
  check(false, "TopK's values should be refused")
rescue OD::Error => e
  check(e.message.include?("values"), e.message)
end
if (cc = ENV["CLANG"])
  Dir.mktmpdir do |d|
    [gated.([], ["d"]), tk].flat_map(&:calls).map(&:src).uniq.select { |s| s.include?("void nx_") }.each_with_index do |src, i|
      File.write(f = File.join(d, "k#{i}.c"), DG.body(src))
      check(system(cc, "--target=hexagon", "-mcpu=hexagonv68", "-mhvx=v68", "-mhvx-length=128b", "-O2", "-ffreestanding", "-Werror",
                   "-Wno-unused-function", "-c", f, "-o", "#{f}.o"), "kernel #{src[/void (nx_\w+)/, 1]} compiles with #{cc}")
    end
  end
end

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

# a list of floats (the draft heads' token ids) looked up by index, and a norm over more than the L2 keeps, which fetches ahead
lst = OM::Model.new(9, { "" => 23 }, OM::Graph.new("g", [OM::Node.new("Gather", "", "ga", %w[ids i], ["y"], { "axis" => 0 })],
                                                   { "ids" => OM::Tensor.new("ids", OM::FLOAT, [300], (0...300).map { |i| 3.0 * i }.pack("e*")) },
                                                   [OM::Value.new("i", OM::INT64, [8, 4])], [OM::Value.new("y", OM::FLOAT, [8, 4])], {}))
lc = OD.capture(lst)[0].calls
check(lc.map(&:name).any? { |n| n.start_with?("nx_gather_32of300") }, "Gather from a float list: #{lc.map(&:name)}")
ahead = "if (u == lo) __asm__ volatile(\"l2fetch"
big = [OD::OPS.rms_norm(64, 2560, 1e-6), OD::OPS.rms_norm(1536, 128, 1e-6)]
check(big.all? { |_, src, _| src.include?(ahead) } && !OD::OPS.rms_norm(8, 2560, 1e-6)[1].include?(ahead),
      "norms over more than 256 KB fetch their rows ahead, small ones do not")
if (cc = ENV["CLANG"])
  Dir.mktmpdir do |d|
    [*lc.map(&:src), *big.map { |b| b[1] }].select { |s| s.include?("void nx_") }.each_with_index do |src, i|
      File.write(f = File.join(d, "k#{i}.c"), DG.body(src))
      check(system(cc, "--target=hexagon", "-mcpu=hexagonv68", "-mhvx=v68", "-mhvx-length=128b", "-O2", "-ffreestanding", "-Werror",
                   "-Wno-unused-function", "-c", f, "-o", "#{f}.o"), "kernel #{src[/void (nx_\w+)/, 1]} compiles with #{cc}")
    end
  end
end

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
