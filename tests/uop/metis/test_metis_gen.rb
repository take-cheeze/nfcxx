#!/usr/bin/env ruby
# frozen_string_literal: true
# The Metis generator (scripts/uopgen/targets/metis_{nd,lower,emit}.rb) on graphs built here. Bit-for-bit agreement
# with the Python generator it ports is checked on exported models with metis_gen.rb --compare
# (docs/notes/uop-metis-gen.md); this file covers the pieces and the rewrites' patterns.
require "tmpdir"
require_relative "../../../scripts/uopgen/targets/metis_emit"

M = UopGen::MetisGen
$checks = 0

def check(cond, msg = "assertion failed")
  $checks += 1
  abort "FAIL: #{msg}" unless cond
end

# 1. Python's float repr, float32 / float18 rounding
{ 1e15 => "1000000000000000.0", 1e16 => "1e+16", 1e-5 => "1e-05", 0.0001 => "0.0001", 255.0 => "255.0", -128.0 => "-128.0",
  1.5e-7 => "1.5e-07", 0.1 => "0.1", 1.0 / 3 => "0.3333333333333333", 12_345_678_901_234.5 => "12345678901234.5" }.each do |x, s|
  check(M.py_repr(x) == s, "py_repr(#{x}) = #{M.py_repr(x)}, want #{s}")
end
check(M.py_lit(true) == "True" && M.py_lit(false) == "False", "py_lit bools")
check(M.f32(0.1) == 0.10000000149011612, "f32(0.1)")
check(M.rf18(1.0) == 1.0, "rf18(1)")
check(M.rf18(1.0 + 2**-11) == 1.0, "rf18 tie to even (down)")
check(M.rf18(1.0 + 3 * 2**-11) == 1.0 + 2**-9, "rf18 tie to even (up)")
check(M.rf18(1.0 + 2**-11 + 2**-20) == 1.0 + 2**-10, "rf18 above the tie")

# 2. arrays
a = M::ND.new("int64", [2, 3, 4], (0...24).to_a)
t = a.transpose(2, 0, 1)
check(t.shape == [4, 2, 3] && t[3, 1, 2] == a[1, 2, 3] && t[0, 1, 0] == a[1, 0, 0], "transpose")
check(a.reshape(6, -1).shape == [6, 4] && a.rows(1, 2).data == (12...24).to_a, "reshape / rows")

# 3. weight packers
w = M::ND.new("int8", [64, 2, 3, 3], Array.new(64 * 2 * 9) { |i| (i % 251) - 125 })
p1 = M::Pack.weight(w)
check(p1.shape == [1, 3, 3, 2, 64] && p1[0, 2, 1, 1, 5] == w[5, 1, 2, 1], "pack_weight")
p2 = M::Pack.weight(w, 2, 1) # ICR 2: replica 1 is shifted one column
check(p2.shape == [2, 3, 4, 2, 64] && p2[1, 0, 1, 0, 7] == w[7, 0, 0, 0] && p2[1, 0, 0, 0, 7].zero? && p2[0, 0, 3, 0, 7].zero?,
      "pack_weight icr 2")
rows = M::ND.new("int64", [64], Array.new(64) { |i| (i * 37 % 300) - 150 })
bb = M::Pack.bias_block(rows)
check((0...64).all? { |o| (0...64).sum { |l| bb[0, l, o] } == rows.data[o] }, "bias_block lane sums")
check(bb.data.all? { |v| v.abs <= 127 }, "bias_block int8")

# 4. a small ResNet-like graph: stem conv 7x7/s2 + maxpool 3/2/1, a bottleneck with residual, a 10-way 1x1 head
rng = Random.new(1)
nd8 = ->(shape) { M::ND.new("int8", shape, Array.new(shape.reduce(:*)) { rng.rand(-20..20) }) }
f32 = ->(vals) { M::ND.new("float32", [vals.size], vals.map { |v| M.f32(v) }) }
conv = lambda do |name, src, co, ci, k, s, p, shape, relu, m, b, dtype|
  M::GNode.new("conv", name, [src], shape, dtype,
               { "w" => nd8.call([co, ci, k, k]), "m" => f32.call(Array.new(co, m)), "b" => f32.call(Array.new(co) { |i| b + i % 5 }),
                 "stride" => s, "padding" => p, "groups" => 1, "relu" => relu, "clip_hi" => nil, "lut" => nil, "out" => "int8" })
end
nodes = [
  M::GNode.new("input", "x", [], [3, 32, 32], "int8", {}),
  conv.call("stem", "x", 64, 3, 7, 2, 3, [64, 16, 16], true, 0.002, 3.0, "uint8"),
  M::GNode.new("maxpool", "mp", ["stem"], [64, 8, 8], "uint8", { "k" => 3, "s" => 2, "p" => 1 }),
  conv.call("a", "mp", 64, 64, 1, 1, 0, [64, 8, 8], true, 0.003, -2.0, "uint8"),
  conv.call("b", "a", 64, 64, 3, 1, 1, [64, 8, 8], true, 0.001, 1.0, "uint8"),
  conv.call("c", "b", 64, 64, 1, 1, 0, [64, 8, 8], false, 0.25, 0.5, "int8"),
  M::GNode.new("add", "o", %w[c mp], [64, 8, 8], "uint8", { "relu" => true }),
  conv.call("fc", "o", 10, 64, 1, 1, 0, [10, 8, 8], false, 0.004, 0.25, "int8"),
  M::GNode.new("gap", "pool", ["fc"], [10, 1, 1], "float32", { "out" => "float32", "scale" => nil })
]
g = M::Graph.new(nodes, ["pool"])
ir = M::Lower.lower(g, { "fuse_min_hw" => 64 })
kinds = ir.ops.map(&:kind)
check(kinds == %w[input conv maxpool conv conv convres conv gap], "lowered op kinds #{kinds}")
x = ir.ops[0]
st = ir.producer("stem").a["stem"]
check(x.a["layout"] == "stem" && st["border"] && st["oh"] == 17 && x.a["rows"] == 39 && x.a["cols"] == 64, "stem: border, unpacked input")
check(ir.producer("mp").a["p"].zero?, "stem border is the maxpool padding")
check(ir.producer("stem").a["b"].nil? && st["c0"] == 32, "stem bias on the indicator channel")
check(%w[stem mp a b o].all? { |n| ir.t[n].off }, "relu outputs offset-stored")
res = ir.producer("o")
check(res.a["kparts"].data.uniq == [4] && res.a["m"].data.uniq == [0.25], "fused residual: K = 4")
check(ir.producer("b").a["pad_val"] == -128 && ir.padneg, "3x3 conv on an offset input pads -128")
check(!ir.producer("a").a["rows"].nil? && ir.producer("a").a["b"].nil?, "1x1 conv: MVM bias row")
fc = ir.producer("fc")
check(!fc.a["rows"].nil? && fc.a["m"].data[10..].uniq == [1.0], "padded channels do not block the MVM bias")

# fused residual refused when m is not 1/K
g2 = M::Graph.new(nodes.map { |n| n.name == "c" ? conv.call("c", "b", 64, 64, 1, 1, 0, [64, 8, 8], false, 0.0003, 0.5, "int8") : n }, ["pool"])
ir2 = M::Lower.lower(g2, { "fuse_min_hw" => 64 })
check(ir2.ops.map(&:kind).include?("add") && ir2.notes.any? { |s| s.start_with?("o: not fused, m is not 1/K") }, "res_snap_tol")

# basic block (3x3 branch conv, unfused relu add) read by a 3x3 conv whose offset fold is far above fold_max: a relu
# add has to be offset-stored, so the reader takes the fold (real ResNet-18's l4_1a: 29973)
g4 = M::Graph.new([
                    M::GNode.new("input", "x", [], [64, 8, 8], "int8", {}),
                    conv.call("a", "x", 64, 64, 3, 1, 1, [64, 8, 8], true, 0.003, 1.0, "uint8"),
                    conv.call("b", "a", 64, 64, 3, 1, 1, [64, 8, 8], false, 0.002, 0.5, "int8"),
                    conv.call("i", "x", 64, 64, 1, 1, 0, [64, 8, 8], true, 0.004, 0.0, "uint8"),
                    M::GNode.new("add", "o", %w[b i], [64, 8, 8], "uint8", { "relu" => true }),
                    conv.call("d", "o", 64, 64, 3, 1, 1, [64, 8, 8], false, 1.0, 0.0, "int8")
                  ], ["d"])
ir4 = M::Lower.lower(g4)
check(ir4.t["o"].off && ir4.producer("d").a["pad_val"] == -128 &&
      ir4.notes.any? { |s| s.start_with?("d: offset fold up to") }, "relu add offset-stored whatever its reader's fold")
ir5 = M::Lower.lower(g4, { "fold_max" => 1.0 }) # b's fold (~100) over it: a (a conv output) is not offset-stored
check(ir4.t["a"].off && !ir5.t["a"].off && ir5.t["o"].off, "fold_max option")

# halve: a relu output read by a QMul cannot be offset-stored; it is stored at half scale, the reader rescaled
# post: a per-channel multiplier after a LUT is the chain's last step
lut = M::LUT.new(M::ND.new("float32", [64], (0...16).map { |i| i - 8.0 } + Array.new(16, 0.5) + Array.new(16, 1.0) + Array.new(16, 0.0)))
c3 = conv.call("c3", "x", 64, 64, 1, 1, 0, [64, 8, 8], false, 0.01, 0.0, "int8")
c3.layer.merge!("lut" => lut, "post" => f32.call(Array.new(64) { |i| 0.5 + i / 64.0 }))
g3 = M::Graph.new([
                    M::GNode.new("input", "x", [], [64, 8, 8], "int8", {}),
                    conv.call("c1", "x", 64, 64, 1, 1, 0, [64, 8, 8], true, 0.01, 1.0, "uint8"),
                    conv.call("c2", "x", 64, 64, 1, 1, 0, [64, 8, 8], false, 0.01, 0.0, "int8"),
                    M::GNode.new("mul", "q", %w[c1 c2], [64, 8, 8], "int8", { "scale" => 0.125 }),
                    c3,
                    M::GNode.new("add", "o", %w[q c3], [64, 8, 8], "int8", { "relu" => false })
                  ], ["o"])
ir3 = M::Lower.lower(g3)
check(!ir3.t["c1"].off && ir3.producer("c1").a["m"].data[0] == M.f32(0.005) && ir3.producer("q").a["scale"] == 0.25,
      "halve: c1 at half scale, the QMul's scale doubled")
check(ir3.notes.any? { |s| s.include?("stored at half scale (no offset possible): ['c1']") }, "halve note")
em3 = M::Emitter.new(ir3, 8)
src3 = em3.source(8, 4)
check(src3.include?("[cdc.mul(M_c3), cdc.add(B_c3), cdc.lut(L_c3), cdc.mul(P_c3)]") && em3.ns["P_c3"].data[1] == M.f32(0.5 + 1 / 64.0),
      "post: the chain's last step")

# 5. the program
em = M::Emitter.new(ir, 8)
src = em.source(8, 4)
check(src.start_with?("@A.ir_module\nclass Net:\n    @A.prim_func\n    def main(x: A.Buffer((8, 39, 4, 1), \"int8x64\", scope=A.DDR)):"),
      "program header")
check(src.include?("icr_factor=8, swicr=True") && src.include?("fused_conv.res_conv(") && src.include?("fused_conv.conv1x1_bias("),
      "stem / residual / MVM-bias ops")
check(em.segs.map { |s| s[1] } == [1, 4, 8] && src.include?("A.output(out0)"), "segments: batch 1 first, B28 from the 17 px stem output on, then BB")
check(em.ns["W_stem"].shape == [8, 7, 2, 64, 64] && em.ns["W_o"].shape == [1, 2 * 64, 64], "constants (W_o: z = [b | identity], no bias row at m = 0.25)")
Dir.mktmpdir do |d|
  ir.save(d)
  em.save_consts(d)
  r = M::BlobReader.new(d, "consts")
  back = r.decode(r.doc["consts"])
  check(back["W_o"] == em.ns["W_o"] && back["B_stem"].nil?, "blob round trip")
end

puts "#{$checks} checks passed"
