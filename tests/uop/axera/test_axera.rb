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

puts "#{$checks} checks passed"
