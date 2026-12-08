#!/usr/bin/env ruby
# frozen_string_literal: true

require_relative "../../../scripts/uopgen/targets/xdna_layer_engine"

X = UopGen::XdnaLayerEngine

$passed = 0
def check(cond, msg)
  raise "FAIL: #{msg}" unless cond

  $passed += 1
end

# 1. Constants & descriptor word indices match kernels/layer_engine.cc
check(X::SLOT_BYTES == 16_384, "SLOT_BYTES = 16384")
check(X::DESC_BYTES == 192 && X::DESC_WORDS == 48, "DESC_BYTES = 192")
check(X::D_NB == 18 && X::D_KSZ == 36, "descriptor enum indices")

# 2. Layout math & arena roundtrip
lay = X.layout_for(64, 4, 4) # nb=8, nbc=1, ncp=8, pixels=16
check(lay.nb == 8 && lay.nbc == 1 && lay.ncp == 8 && lay.pixels == 16, "layout_for(64, 4, 4)")
dense = (0...(16 * 64)).map { |i| (i * 7 + 3) & 0xFF }.pack("C*")
slot = X.to_arena(dense, lay)
check(slot.bytesize == X::SLOT_BYTES, "to_arena produces SLOT_BYTES")
rt = X.from_arena(slot, lay)
check(rt == dense, "from_arena(to_arena(dense)) roundtrip exact")

# 3. Non-uniform layout (channels > 32 * 8 => nbc = 2)
lay_big = X.layout_for(320, 2, 2) # nb=40, nbc=2, ncp=20
check(lay_big.nb == 40 && lay_big.nbc == 2 && lay_big.ncp == 20, "layout_for(320, 2, 2)")
dense_big = (0...(4 * 320)).map { |i| (i * 13 + 5) & 0xFF }.pack("C*")
check(X.from_arena(X.to_arena(dense_big, lay_big), lay_big) == dense_big, "large arena roundtrip")

# 4. valid_taps pruning on 1x1 spatial map vs 4x4 spatial map
check(X.valid_taps(1, 1, 1, 1, 1) == [4], "1x1 map only uses centre tap 4")
check(X.valid_taps(4, 4, 4, 4, 1) == (0..8).to_a, "4x4 map uses all 9 taps")

# 5. Conv 1x1 packing, descriptor verification, and reference evaluator
w1 = X::WeightTensor.new(16, 16, 1, 1, (0...256).map { |i| ((i % 7) - 3) })
b1 = (0...16).map { |i| i * 4 }
j1 = X::Job.new(
  name: "conv1x1",
  weight: w1,
  bias: b1,
  in_slot: 0,
  out_slot: 1,
  in_layout: X.layout_for(16, 2, 2),
  stride: 1,
  shift: 2,
  relu: true,
  in_flip: true,
  out_flip: true
)
check(!j1.gather? && j1.taps == [0], "1x1 stride-1 conv uses direct mode")
check(X.n_chunks(j1, X::ENGINE_SLOT_BYTES - X::DESC_BYTES) == 1, "small 1x1 conv fits 1 chunk")
packed1 = X.pack_job(j1, X::ENGINE_SLOT_BYTES)
check(packed1.length == X::COLS && packed1[0].length == 1 && packed1[0][0].length == X::ROWS, "packed shape [8][1][4]")
d0 = X.unpack_desc(packed1[0][0][0])
check(d0[X::D_MODE] == X::MODE_CONV_DIRECT && d0[X::D_NB] == 1 && d0[X::D_FIRST] == 1 && d0[X::D_LAST] == 1,
      "core 0 conv descriptor")
# Verify weight tile layout B[k][n] = W[oc=n][ic=k]
tile0 = packed1[0][0][0][X::DESC_BYTES, 64].unpack("c*")
check(tile0[0] == w1[0, 0, 0, 0] && tile0[1] == w1[1, 0, 0, 0] && tile0[8] == w1[0, 1, 0, 0],
      "weight tile transpose B[k][n]=W[n][k]")

act1 = (0...(4 * 16)).map { |i| 128 + (i % 5) }.pack("C*")
ref1 = X.reference(j1, act1)
check(ref1.bytesize == 4 * 16 && ref1.bytes.all? { |b| b >= 128 }, "relu+out_flip output >= 128")

# 6. Multi-chunk 3x3 Conv packing (force chunking with smaller slot size)
w3 = X::WeightTensor.new(64, 64, 3, 3, Array.new(64 * 64 * 9, 1))
j3 = X::Job.new(
  name: "conv3x3",
  weight: w3,
  bias: Array.new(64, 0),
  in_slot: 1,
  out_slot: 2,
  in_layout: X.layout_for(64, 4, 4),
  stride: 1,
  shift: 4
)
check(j3.gather? && j3.taps.length == 9, "3x3 conv uses gather mode with 9 taps")
nch = X.n_chunks(j3, 2048 - X::DESC_BYTES)
check(nch > 1, "3x3 conv chunks across multiple weight objects (nch=#{nch})")
packed3 = X.pack_job(j3, 2048)
d_first = X.unpack_desc(packed3[0][0][0])
d_last = X.unpack_desc(packed3[0][nch - 1][0])
check(d_first[X::D_FIRST] == 1 && d_first[X::D_LAST] == 0, "first chunk flags")
check(d_last[X::D_FIRST] == 0 && d_last[X::D_LAST] == 1, "last chunk flags")

# 7. Depthwise 3x3 + channel padding to multiple of 8
w_dw = X::WeightTensor.new(10, 1, 3, 3, Array.new(10 * 9, 1))
j_dw = X::Job.new(
  name: "dw3x3",
  weight: w_dw,
  bias: Array.new(10, 0),
  in_slot: 0,
  out_slot: 1,
  in_layout: X.layout_for(16, 3, 3),
  shift: 1,
  relu: false,
  in_flip: true,
  out_flip: true,
  kind: "dw"
)
check(j_dw.weight.oc == 16 && j_dw.out_layout.nb == 2, "dw pads oc=10 -> 16")
packed_dw = X.pack_job(j_dw, X::ENGINE_SLOT_BYTES)
check(X.unpack_desc(packed_dw[0][0][0])[X::D_MODE] == X::MODE_DW, "dw mode=4")

# 8. LUT + Residual Add packing & reference
tbl = (0...256).map { |i| 255 - i }
j_lut = X::Job.new(
  name: "silu_lut",
  weight: X::WeightTensor.new(16, 1, 1, 1),
  bias: Array.new(16, 0),
  in_slot: 0,
  out_slot: 1,
  in_layout: X.layout_for(16, 2, 2),
  kind: "lut",
  table: tbl
)
packed_lut = X.pack_job(j_lut)
check(X.unpack_desc(packed_lut[0][0][0])[X::D_MODE] == X::MODE_LUT, "lut mode=5")
check(packed_lut[0][0][0][X::DESC_BYTES, 256].bytes == tbl, "lut 256-byte table embedded")
check(X.reference(j_lut, [0, 10, 255].pack("C*")).bytes == [255, 245, 0], "lut reference")

j_add = X::Job.new(
  name: "res_add",
  weight: X::WeightTensor.new(16, 1, 1, 1),
  bias: Array.new(16, 0),
  in_slot: 0,
  out_slot: 2,
  res_slot: 1,
  in_layout: X.layout_for(16, 2, 2),
  b_layout: X.layout_for(16, 2, 2),
  ea: 0,
  eb: 0,
  kind: "add"
)
a_buf = Array.new(64, 138).pack("C*") # +10
b_buf = Array.new(64, 148).pack("C*") # +20
check(X.reference(j_add, a_buf, b_buf).bytes.all? { |v| v == 158 }, "add reference (+10 + +20 = +30)")

# 9. Slot reuse allocator (assign_slots) with residual branch
lay16 = X.layout_for(16, 2, 2)
mk_dummy = lambda do |name, i_s, o_s, r_s = nil|
  X::Job.new(
    name: name,
    weight: X::WeightTensor.new(16, 16, 1, 1),
    bias: Array.new(16, 0),
    in_slot: i_s,
    out_slot: o_s,
    res_slot: r_s,
    in_layout: lay16
  )
end
jobs = [
  mk_dummy.call("j0", 0, 1),
  mk_dummy.call("j1", 1, 2),
  mk_dummy.call("j2", 2, 3, 1), # reads 2 and residual 1
  mk_dummy.call("j3", 3, 4),
  mk_dummy.call("j4", 4, 5)
]
mapping = {}
n_slots = X.assign_slots(jobs, keep: [5], mapping: mapping)
check(n_slots == 4, "assign_slots reuses slots (expected 4, got #{n_slots})")
check(mapping[0] == 0, "pinned input slot 0 stays 0")
check(jobs[2].res_slot == jobs[0].out_slot, "residual slot mapping preserved")
check(X.arena_slots(jobs) <= n_slots, "arena_slots consistent with assign_slots")

# 10. Read-before-write error detection
bad_jobs = [mk_dummy.call("bad", 99, 1)]
raised = false
begin
  X.assign_slots(bad_jobs)
rescue ArgumentError
  raised = true
end
check(raised, "assign_slots detects read-before-write")

puts "tests/uop/xdna/test_layer_engine.rb: #{$passed} checks passed"
