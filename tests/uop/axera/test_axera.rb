#!/usr/bin/env ruby
# frozen_string_literal: true
require "stringio"
require_relative "../../../scripts/uopgen/targets/axera"

A = UopGen::Axera
$checks = 0

def check(cond, msg = "assertion failed")
  $checks += 1
  abort "FAIL: #{msg}" unless cond
end

def check_raises(msg)
  $checks += 1
  raised = false
  begin
    yield
  rescue A::Error
    raised = true
  end
  abort "FAIL: expected UopGen::Axera::Error (#{msg})" unless raised
end

# 1. ScheduleIR planning from graph_json format
graph_doc = {
  "version" => 1,
  "nodes" => [
    { "op" => "VAR", "dtype" => "float32", "shape" => [1, 64, 56, 56], "arg" => [], "src" => [], "name" => "x" },
    { "op" => "VAR", "dtype" => "float32", "shape" => [1, 64, 56, 56], "arg" => [], "src" => [], "name" => "z" },
    { "op" => "CONST", "dtype" => "float32", "shape" => [1, 64, 56, 56], "arg" => [], "src" => [], "value" => "0x0p+0" },
    { "op" => "MAX", "dtype" => "float32", "shape" => [1, 64, 56, 56], "arg" => [], "src" => [0, 2] },
    { "op" => "ADD", "dtype" => "float32", "shape" => [1, 64, 56, 56], "arg" => [], "src" => [3, 1] },
    { "op" => "PERMUTE", "dtype" => "float32", "shape" => [1, 56, 56, 64], "arg" => [0, 2, 3, 1], "src" => [4] },
    { "op" => "REDUCE_SUM", "dtype" => "float32", "shape" => [1, 1, 1, 64], "arg" => [1, 2], "src" => [5] }
  ],
  "roots" => [6],
  "inputs" => %w[x z]
}
g = UopGen::Graph.load(StringIO.new(JSON.generate(graph_doc)))
sched = A.plan(g)
check(sched[:schema_version] == 1, "schema_version")
check(sched[:kernels].map { |k| k[:chain] } == %w[Relu Add Transpose ReduceSum], "kernel chains")
check(sched[:dependencies].size == 3, "dependencies")
check(sched[:memory_size] > 0, "memory_size")

# Refusals
bad_const_add = UopGen::Graph.load(StringIO.new(JSON.generate({
  "version" => 1,
  "nodes" => [
    { "op" => "VAR", "dtype" => "float32", "shape" => [1, 64, 56, 56], "arg" => [], "src" => [], "name" => "x" },
    { "op" => "CONST", "dtype" => "float32", "shape" => [1, 64, 56, 56], "arg" => [], "src" => [], "value" => "0x1p+0" },
    { "op" => "ADD", "dtype" => "float32", "shape" => [1, 64, 56, 56], "arg" => [], "src" => [0, 1] }
  ],
  "roots" => [2], "inputs" => ["x"]
})))
check_raises("const binary operand") { A.plan(bad_const_add) }

# 2. Quantizers
q = A.codes_of([-1.0, 0.0, 0.5, 1.0, 0.0, 0.0, 0.0, 0.0], 2)
check(q == [0, 128, 192, 255, 128, 128, 128, 128], "codes_of")
lq = A.llm_codes_of([-2.0, 0.0, 1.0, 2.0], 1, 4)
check(lq[0] == 0 && lq[1] == 128, "llm_codes_of")

# 3. DMA & two-input elementwise tile predictors
check(A.relu_tile_words([1, 32, 32, 32]) == [0] * 10, "untiled relu")
t1 = A.relu_tile_words([1, 64, 56, 56])
check(t1.size == 40 && t1[0, 4] == [0, 200_704, 602_112, 401_408], "tiled relu 1x64x56x56")
t4 = A.relu_tile_words([4, 64, 56, 56])
check(t4.size == 80 && t4[0, 8] == [0, 401_408, 1_605_632, 1_204_224, 802_816, 2_007_040, 2_408_448, 2_809_856], "tiled relu 4x64x56x56")
sub_p = A.two_input_params("Sub", [1, 64, 56, 56], 0.1, 0.2, 0.3)
check(sub_p.bytesize == 244 && sub_p.byteslice(0, 4).unpack("C4") == [171, 42, 85, 85], "sub header+body")
check(A.two_input_params("Add", [1, 64, 56, 56], 0.1, 0.1, 0.3).bytesize == 242, "add dedup header")
check(A.two_input_params("Mul", [1, 64, 56, 56], 0.1, 0.2, 0.3).bytesize == 240, "mul no header")
check_raises("C == 1") { A.relu_tile_words([16, 1, 64, 3136]) }
check_raises("N*C >= 2048") { A.two_input_params("Add", [16, 128, 28, 28], 0.1, 0.2, 0.3) }

# 4. TENG floats
check(A.teng_floats("Relu", 0.5).bytesize == 8, "relu teng floats")
check(A.teng_floats("Sqrt", 0.5, 0.5).bytesize == 8, "sqrt equal teng floats")
check(A.teng_floats("Sqrt", 0.5, 0.25).bytesize == 12, "sqrt distinct teng floats")

# 5. Transpose tile predictor
check(A.transpose_tile_words(32, 32) == [0] * 10, "untiled transpose")
tc1 = A.transpose_tile_words(128, 256)
check(tc1.size == 40 && tc1[0, 8] == [0, 256, 512, 768, 0, 32_768, 98_304, 65_536], "C-tiled transpose")
tc2 = A.transpose_tile_words(512, 256)
check(tc2[5, 3] == [131_072, 393_216, 262_144], "multi-chunk transpose")
check(A.transpose_tile_words(128, 130).size == 40, "R-tiled transpose")
check_raises("R-tiled wide elem") { A.transpose_tile_words(128, 130, 8) }

# 6. Short-unit LZ77 codec
raw = ((0..31).to_a * 8).pack("C*")
enc = A.short_unit_encode(raw)
check(enc.bytesize == 54 && A.short_unit_decode(enc) == raw, "short_unit roundtrip")
check_raises("truncated literal") { A.short_unit_decode([10, 1, 2].pack("C*")) }

# 7. MCodeProgram + FlatBuffers manifest parser & validator
prog = A::MCodeProgram.new
prog.verb(0xA7, 0x00, 0x00, [0x01, 0x02, 0x03, 0x04])
    .short_unit(1, [0x10, 0x20], 0x81, 0x04)
    .bare(0x82, 0x06)
    .raw(0x00)
check(prog.record_count == 4 && prog.encode.bytesize == 16, "MCodeProgram encode")

raw_seg1 = ("\xA7" + "\x00" * 15).b
comp_seg1 = A.short_unit_encode(raw_seg1)
blob = ("\x00" * 16).b + ("\xA7" + "\x00" * 15).b + comp_seg1 + ("\x00" * (32 - comp_seg1.bytesize)).b
vec = 64
blob[0, 4] = [vec].pack("V")
blob << [2, 12, 0, 0].pack("V4") # placeholder for rel_off[1]
blob << [-16, 4, comp_seg1.bytesize, 0].pack("l<V3")
blob << [16, 12, 0, 0, 4, 0, 0, 8].pack("v8")
t1_pos = blob.bytesize
blob[72, 4] = [t1_pos - 72].pack("V")
blob << [-8, 2].pack("l<V") << [10, 8, 0, 0, 4].pack("v5")

man = A.mcode_parse_manifest(blob)
check(man[:header_bytes] == 16 && man[:segments].size == 2 && A.mcode_check_manifest(blob).empty?, "mcode manifest")
bad = blob.dup
bad.setbyte(16, 0)
check(!A.mcode_check_manifest(bad).empty?, "mcode corruption caught")

# 8. Conv scaffold arithmetic, bit-plane emitter, and binary_op_scale_emit
offs, tot = A.conv_tile_offsets(128, 128, 3)
check(offs.size == 4 && offs[0] == { channel: 0, width: 32, weight_start: 0, bias_start: 36_864, m_start: 36_992 } &&
      tot == 148_480, "conv_tile_offsets 128->128")
bt, ms = A.conv_scaffold_values(Array.new(2 * 27, 130), 0.1, 128, 0.2, 128, [0.05, 0.1], [0.5, -0.5], 2)
check((bt[0] - -42.3).abs < 1e-4 && (bt[1] - -220.1).abs < 1e-4 && (ms[0] - 0.025).abs < 1e-6, "conv_scaffold_values")

# bit-plane emit: reverse bit 0 of byte 0 and bit 7 of byte 1 from code[0]
ref_tbl = [0b0000_0000, 0b0000_0000].pack("C2")
bmap = [-1] * 16
bmap[0] = 0       # dst byte 0 bit 0 <- code[0] bit 0
bmap[8 + 7] = 7   # dst byte 1 bit 7 <- code[0] bit 7
emitted = A.emit_bit_planes(ref_tbl, bmap, [0b1000_0001])
check(emitted.unpack("C2") == [0b0000_0001, 0b1000_0000], "emit_bit_planes")

mul_vals = A.binary_op_values("Mul", 0.1, 0.2, 0.3)
check(mul_vals.map { |v| [v[:name], v[:bits], v[:regs].size] } ==
      [["1/s_x", 0x41200000, 8], ["1/s_z", 0x40A00000, 8], ["s_y/(s_x*s_z)", 0x41700000, 8], ["s_y", 0x3E99999A, 8]],
      "binary_op_values Mul")
div_vals = A.binary_op_values("Div", 0.1, 0.2, 0.3)
check(div_vals[2][:bits] == 0x3FD55555, "binary_op_values Div")
q15 = A.binary_q15_header("Add", 0.6, 0.2, 0.3)
check(q15[:shift_reg] == 13 && q15[:bytes].unpack("v2") == [16_384, 5_461], "binary_q15_header k=2")

# 9. MatMul scale roles, npu_params, and Reshape rational polynomial fit
new_lane = A.matmul_retarget_lane(A.f32_bits(1.0 / 0.1), [0.1, 0.2, 0.3], [0.25, 0.5, 0.75])
check(new_lane == A.f32_bits(1.0 / 0.25), "matmul_retarget_lane 1/s_A")
check_raises("matmul unknown role") { A.matmul_retarget_lane(0x12345678, [0.1, 0.2, 0.3], [0.2, 0.4, 0.6]) }
check(A.matmul_zero_point_ok?(0, 0) && !A.matmul_zero_point_ok?(0, 1), "matmul_zero_point_ok?")
mm_p = A.matmul_npu_params(10, 0.1, 0.2, 0.5, 128)
check(mm_p.bytesize == 16 * 4 * 2, "matmul_npu_params padded to 16")

xs = [40, 44, 56, 60, 64]
ys = xs.map { |c| 3 * c * c + 5 * c + 7 }
coeffs = A.fit_poly_rational(xs, ys)
check(coeffs == [Rational(7), Rational(5), Rational(3)], "fit_poly_rational exact")
check(A.eval_poly_rational(coeffs, 48) == 3 * 48 * 48 + 5 * 48 + 7, "eval_poly_rational")
check_raises("degree > 2") { A.fit_poly_rational([1, 2, 3, 4], [1, 8, 27, 64]) }

# 10. Misc ops (ReduceSum/ReduceMean/Softmax/Log/Neg) and Memory ops (Slice/Gather)
rm_roles = A.misc_op_scale_roles("ReduceMean", 0.2, 0.5, 49)
check(rm_roles["s_x/(s_y*N)"] == A.f32_bits(A.f32_round(0.2) / (A.f32_round(0.5) * 49.0)), "ReduceMean role")
check(A.neg_zp_y(128) == 127, "neg_zp_y")
lut = A.log_lut_entries(0.1, 128, 0.05, 128)
check(lut.size == 258 && lut[0].zero? && lut[256] == lut[255] && lut[257].zero?, "log_lut_entries")

# ReduceSum zp=128/128 elides requant 0x1b10; zp=64/0 elides output 0x1b10
w_sym = A.reducesum_zp_stage_writes(128, 128, 4)
check(w_sym == [[0x1A90, 0], [0x1B10, 128], [0x1A90, 512], [0x1A90, 128], [0x1B10, 0]], "reducesum sym elision")
w_asym = A.reducesum_zp_stage_writes(64, 0, 4)
check(w_asym == [[0x1A90, 0], [0x1B10, 64], [0x1A90, 256], [0x1B10, 0], [0x1A90, 0]], "reducesum asym elision")
check_raises("zp_x == 0") { A.reducesum_zp_stage_writes(0, 128, 4) }

sl = A.slice_npu_params(2, 4)
check(sl.bytesize == 40 && sl.unpack("Q<5") == [8, 8, 8, 8, 8], "slice_npu_params")
gt = A.gather_npu_params([0, 2, 4, 6])
check(gt.bytesize == 16 && gt.unpack("V4") == [0, 2, 4, 6], "gather_npu_params")

# 11. mcode_relayout_segment: grow compressed segment 1 from 32 to 64 bytes
big_comp_64 = ("\x27\xA7" + "\x00" * 39).b  # 41 bytes (decodes to 40 = 5*8 bytes) -> pads to 64 bytes
relaid = A.mcode_relayout_segment(blob, 1, big_comp_64)
man2 = A.mcode_parse_manifest(relaid)
check(man2[:segments][1][:length] == 64 && man2[:segments][1][:compressed_len] == big_comp_64.bytesize, "relayout seg1 grew")
check(A.mcode_check_manifest(relaid).empty?, "relayout passes check_manifest")

# 12. build_npu_graph_info from ScheduleIR
ginfo = A.build_npu_graph_info(sched, mcode_bytes: relaid.bytesize, npu_params_bytes: 244)
check(ginfo[:segments].size == 4 && ginfo[:inputs].size == 2 && ginfo[:outputs].size == 1, "npu_graph_info counts")
check(ginfo[:mcode_size] == relaid.bytesize && ginfo[:npu_params_size] == 244, "npu_graph_info sizes")

# 13. compose_emit / template_model_generator / graph_generator helpers
tpl_w = [0, 1, 2, 3, 4, 5, 6, 7, 0x3f800000, 0, 0x40000000]
ref_w = [7, 6, 5, 4, 3, 2, 1, 0, 0x3f800000, 0, 0x40000000]
retargeted = A.retarget_compose_gather_params("gather_reshape", tpl_w, ref_w, [15, 14, 13, 12, 11, 10, 9, 8],
                                            mcode_len: 128, template_mcode_len: 128, seg_layout: [[0, 64]], template_seg_layout: [[0, 64]])
check(retargeted.unpack("V*") == [15, 14, 13, 12, 11, 10, 9, 8, 0x3f800000, 0, 0x40000000], "retarget_compose_gather_params")
check_raises("nonzero compose padding") { A.retarget_compose_gather_params("gather_reshape", tpl_w, [0]*8 + [1, 1, 1], [0]*8) }

sig = { inputs: [["x", 1, [1, 1, 4, 16]]], outputs: [["y", 1, [1, 1, 8, 4]]] }
check(A.validate_template_topology(sig, sig, [sig[:inputs], sig[:outputs]], ["neu mode"]), "validate_template_topology")
check_raises("non-neu-mode") { A.validate_template_topology(sig, sig, [sig[:inputs], sig[:outputs]], ["Relu"]) }

sched_re = A.retarget_schedule_names(sched, %w[in0 in1], %w[x y], %w[out0], %w[z])
check(sched_re[:inputs].map { |e| e[:name] } == %w[in0 in1], "retarget_schedule_names inputs")

puts "#{$checks} checks passed"
