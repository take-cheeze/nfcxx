#!/usr/bin/env ruby
# frozen_string_literal: true
# scripts/uopgen/targets/onnx_dsp.rb against the tinygrad fork: int4 matmul models (fixtures/onnx_dsp.json.gz, made by
# mk_onnx_fixture.py) as onnxsim leaves them (com.microsoft::MatMulNBits) must give the calls, kernel sources, weight bytes and
# program lines the fork captures for the same models in its own ONNX form. Between two GEMMs the fork copies the fp16 product
# (its fp32 round trip, fused); nfcxx passes the product on, so that copy is taken out of the fork's calls before comparing.
# Then the weight repack against hmx_q4.rb's packer, the ONNX reader and the refusals.
# Base64 through unpack1("m"): the base64 gem is not a default gem from Ruby 3.4
require "digest"
require "json"
require "tmpdir"
require "zlib"
require_relative "../../../scripts/uopgen/targets/onnx_dsp"

OD = UopGen::OnnxDSP
OM = UopGen::OnnxModel
DG = UopGen::DSPGraph
Q4 = UopGen::HMXQ4
$checks = 0

def check(cond, msg = "assertion failed")
  $checks += 1
  abort "FAIL: #{msg}" unless cond
end

def copy?(c) = c["src"].include?("__fp16* restrict __attribute__((align_value(128))) data1_") &&
                c["src"].include?("*((__fp16128*)((data0_") && !c["src"].include?("convertvector") && !c["name"].start_with?("hmx")

# the fork's capture with each fp16 copy taken out: its readers read the copy's source, the regions renumbered
def without_copies(f)
  calls = f["calls"].map(&:dup)
  regions = f["regions"].each_with_index.to_a
  calls.select { |c| copy?(c) }.each do |c|
    dst, src = c["args"][0][0], c["args"][1][0]
    calls.each { |x| x["args"] = x["args"].map { |a| a[0] == dst ? [src, *a[1..]] : a } }
    regions.reject! { |_, i| i == dst }
  end
  calls.reject! { |c| copy?(c) }
  renum = regions.each_with_index.to_h { |(_, old), i| [old, i] }
  calls.each { |c| c["args"] = c["args"].map { |a| [renum.fetch(a[0]), *a[1..]] } }
  program = f["program"].lines.map(&:chomp).reject { |l| l.start_with?("name ") }
  program[0] = "ncalls #{calls.size}"
  program.insert(program.index { |l| l.start_with?("output ") }, *calls.each_with_index.map { |c, i| "name #{i} #{c["name"]}" })
  f.merge("calls" => calls, "regions" => regions.map(&:first), "output" => [renum.fetch(f["output"][0]), *f["output"][1..]],
          "inputs" => f["inputs"].map { |r| renum.fetch(r) }, "order" => (0...calls.size).to_a, "program" => program.join("\n") + "\n")
end

fix = JSON.parse(Zlib::GzipReader.open(File.join(__dir__, "fixtures/onnx_dsp.json.gz"), &:read))

# 1. the fork's captures
fix.each do |name, f0|
  f = without_copies(f0)
  model = OM.parse(f0["model"].unpack1("m"))
  cap, lines = OD.capture(model)
  check(cap.calls.size == f["calls"].size, "#{name}: #{cap.calls.size} calls, the fork #{f["calls"].size}")
  cap.calls.zip(f["calls"]).each_with_index do |(a, b), i|
    check(a.name == b["name"], "#{name}: call #{i} is #{a.name}, the fork's #{b["name"]}")
    check(DG.body(a.src) == b["src"], "#{name}: call #{i} (#{a.name}) source differs from the fork's")
    check(a.args == b["args"] && a.outs == b["outs"] && a.nthreads == b["nthreads"],
          "#{name}: call #{i} args #{a.args.inspect} x#{a.nthreads}, the fork's #{b["args"].inspect} x#{b["nthreads"]}")
  end
  check(cap.regions.size == f["regions"].size, "#{name}: #{cap.regions.size} regions, the fork #{f["regions"].size}")
  cap.regions.zip(f["regions"]).each_with_index do |(a, b), i|
    check(a.nbytes == b["nbytes"], "#{name}: region #{i} has #{a.nbytes} bytes, the fork's #{b["nbytes"]}")
    check((a.data && Digest::SHA256.hexdigest(a.bytes)) == b["sha256"], "#{name}: region #{i}'s bytes differ from the fork's")
  end
  check(cap.inputs == f["inputs"] && cap.output == f["output"] && cap.env == f["env"] && cap.order == f["order"] && cap.arch == "v68",
        "#{name}: inputs, output, env, order")
  check(lines.join("\n") + "\n" == f["program"], "#{name}: program lines\n#{lines.join("\n")}\nthe fork's\n#{f["program"]}")
end
check(fix.key?("q4_chain_8x256x128x256") && fix["q4_chain_8x256x128x256"]["calls"].count { |c| copy?(c) } == 1,
      "the chain case has the fork's one copy")

# 2. the weight repack against hmx_q4.rb's packer (codes - 8, fp16 scales), from float32 and from fp16 scales
rng = Random.new(5)
k, n = 384, 96
q = Array.new(k * n) { rng.rand(16) - 8 }               # q[k * n + c]
s = Array.new((k / 128) * n) { 0.001 + rng.rand * 0.05 } # s[g * n + c]
codes = (0...n).flat_map { |c| (0...k).step(2).map { |r| (q[r * n + c] + 8) | ((q[(r + 1) * n + c] + 8) << 4) } }.pack("C*")
nbs = (0...n).flat_map { |c| (0...k / 128).map { |g| s[g * n + c] } }
ref_codes, ref_sc = Q4.pack_int4_hmx(q, s.map { |v| Q4.f16_bits(v) }, k, n)
got = OD.pack_matmul_nbits(codes, nbs.pack("e*"), k, n)
check(got[0] == ref_codes.pack("C*") && got[1] == ref_sc.pack("v*"), "MatMulNBits repack (float32 scales) = pack_int4_hmx")
got16 = OD.pack_matmul_nbits(codes, nbs.map { |v| Q4.f16_bits(v) }.pack("v*"), k, n, scale_f16: true)
check(got16 == got, "MatMulNBits repack (fp16 scales)")
begin
  OD.pack_matmul_nbits(codes.byteslice(1..), nbs.pack("e*"), k, n)
  check(false, "short codes refused")
rescue OD::Error => e
  check(e.message.include?("bytes"), "short codes refused")
end

# 3. the reader: attributes, initializers, shapes and opsets of a fixture model
m = OM.parse(fix["q4_1x4x256x96"]["model"].unpack1("m"))
node = m.graph.nodes.find { |x| x.op_type == "MatMulNBits" }
check(node.domain == "com.microsoft" && node["K"] == 256 && node["N"] == 96 && node["bits"] == 4 && node["block_size"] == 128, "MatMulNBits attributes")
w = m.graph.initializers.fetch(node.inputs[1])
check(w.dtype == OM::UINT8 && w.dims == [96, 2, 64] && w.data.bytesize == 96 * 128, "the codes initializer")
check(m.graph.inputs.map { |x| [x.name, x.dtype, x.dims] } == [["x", OM::FLOAT, [1, 4, 256]]], "graph input")
check(m.graph.outputs.map { |x| [x.name, x.dims] } == [["y", [1, 4, 96]]], "graph output")
check(m.opsets["com.microsoft"] == 1 && m.opsets[""] == 21, "opset imports")

# external data: a tensor from OnnxModel::EXTERNAL_LAZY_BYTES on is read from its file when used, a smaller one at load; a capture
# over lazily read weights packs the same regions (DSPGraph.emit makes them as it writes the blob)
pbv = ->(v) { s = +"".b; loop { b = v & 127; v >>= 7; s << (v.zero? ? b : b | 128).chr; break if v.zero? }; s }
pbf = ->(f, bytes) { pbv.((f << 3) | 2) + pbv.(bytes.bytesize) + bytes.b }
ext_tensor = lambda do |name, dims, off, len|
  kv = ->(k, v) { pbf.(13, pbf.(1, k) + pbf.(2, v)) }
  dims.map { |d| pbv.(8) + pbv.(d) }.join + pbv.(16) + pbv.(OM::UINT8) + pbf.(8, name) +
    kv.("location", "w.bin") + kv.("offset", off.to_s) + kv.("length", len.to_s) + pbv.(14 << 3) + pbv.(1)
end
Dir.mktmpdir do |d|
  big = Random.new(3).bytes(OM::EXTERNAL_LAZY_BYTES)
  File.binwrite(File.join(d, "w.bin"), "abcd" + big)
  small = OM.parse_tensor(ext_tensor.("s", [4], 0, 4), d)
  lazy = OM.parse_tensor(ext_tensor.("b", [big.bytesize], 4, big.bytesize), d)
  check(small[:data] == "abcd" && small.data == "abcd", "a small external tensor is read at load")
  check(lazy[:data].nil? && lazy.data == big && lazy.nbytes == big.bytesize && lazy.dims == [big.bytesize], "a large one when used")

  eager = OM.parse(fix["q4_1x4x256x96"]["model"].unpack1("m"))
  late = OM.parse(fix["q4_1x4x256x96"]["model"].unpack1("m"))
  late.graph.initializers.each_value do |t|
    path = File.join(d, t.name)
    File.binwrite(path, t.data)
    t.external = [path, 0, t.data.bytesize]
    t.data = nil
  end
  a, b = OD.capture(eager)[0], OD.capture(late)[0]
  check(a.regions.size == b.regions.size && a.regions.zip(b.regions).all? { |x, y| x.nbytes == y.nbytes && x.bytes == y.bytes } &&
        b.regions.any? { |r| r.data.respond_to?(:call) }, "lazily read weights: the same regions, packed when written")
end

# 4. what is not supported yet is refused by name
def refused(model, what)
  OD.capture(model)
  check(false, "#{what} refused")
rescue OD::Error => e
  check(e.message.include?(what), "#{what}: #{e.message}")
end
fresh = -> { OM.parse(fix["q4_8x256x512"]["model"].unpack1("m")) }
x = fresh.call
x.graph.nodes[0].op_type = "Relu"
x.graph.nodes[0].domain = ""
refused(x, "Relu")
x = fresh.call
x.graph.nodes[0].attrs["bits"] = 8
refused(x, "bits 8")
x = fresh.call
x.graph.inputs[0].dims = [65, 256]
refused(x, "65 rows")
# 33 to 64 rows: the two-set kernel (its header is made by replacing places of the 32-row one, which raises if one is gone)
check(OD.q4_kernel(48, 256, 64)[1].include?("j->bank_tiles = 2 * ng;") && !OD.q4_kernel(32, 256, 64)[1].include?("2 * ng;"), "the 64-row int4 GEMM")
x = fresh.call
x.graph.inputs[0].dims = ["batch", 256]
refused(x, "dynamic shape")

# Softmax(q @ k * 0.125 + m) @ v with a key head for each of 12 query heads (q [12, 1, 8, 64], keys [12, 1, 64, 96]): the fused
# attention too (the mask's stride along the axis of size 1 does not matter)
g1 = "CA46hgIKEQoBcQoBaxIBcyIGTWF0TXVsCg4KAXMKAWMSAXQiA011bAoOCgF0CgFtEgF1IgNBZGQKJQoBdRIBcCIHU29mdG1heCoUCgRheGlzGP" \
     "///////////wGgAQIKEQoBcAoBdhIBeSIGTWF0TXVsEgFnKgsQAUIBY0oEAAAAPlobCgFxEhYKFAgBEhAKAggMCgIIAQoCCAgKAghAWhsKAWsS" \
     "FgoUCAESEAoCCAwKAggBCgIIQAoCCGBaEwoBbRIOCgwIARIICgIICAoCCGBaGwoBdhIWChQIARIQCgIIDAoCCAEKAghgCgIIQGIbCgF5EhYKFA" \
     "gBEhAKAggMCgIIAQoCCAgKAghAQgQKABAX"
names = OD.capture(UopGen::OnnxModel.parse(g1.unpack1("m")))[0].calls.map(&:name)
check(names.size == 1 && names[0].start_with?("nx_attention_12x8x96x64"), "attention with one query head a key head: #{names}")

puts "test_onnx_dsp: #{$checks} checks passed"
