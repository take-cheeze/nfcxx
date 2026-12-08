#!/usr/bin/env ruby
# frozen_string_literal: true
require_relative "../../../scripts/uopgen/targets/hexagon_qdq"

Q = UopGen::HexagonQDQ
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
  rescue Q::Error
    raised = true
  end
  abort "FAIL: expected UopGen::HexagonQDQ::Error (#{msg})" unless raised
end

# 1. Exact parity with tinygrad/nn/onnx_qdq.py (need_rows, r64, add_consts, conv_requant_m)
check(Q.r64(56 * 58) == 3264, "r64(56*58)")
check(Q.need_rows(56, 56, 1, 3, 1) == 3382, "need_rows(56,56,1,3,1)")
check(Q.need_rows(112, 112, 1, 3, 2) == 13_029, "need_rows(112,112,1,3,2)")

ta = Q::QT.new(name: "a", c: 64, h: 56, w: 56, scale: 0.02, zp: 128)
tb = Q::QT.new(name: "b", c: 64, h: 56, w: 56, scale: 0.03, zp: 120)
ty = Q::QT.new(name: "y", c: 64, h: 56, w: 56, scale: 0.05, zp: 125)
ra, rb, fixed = Q.add_consts(ta, tb, ty)
check((ra - 0.3999999761581421).abs < 1e-7, "add_consts ra")
check((rb - 0.5999999642372131).abs < 1e-7, "add_consts rb")
check((fixed - 1.8000106811523438).abs < 1e-6, "add_consts fixed")
check((Q.conv_requant_m(0.02, 0.01, 0.05) - 0.004).abs < 1e-6, "conv_requant_m")

# 2. QDQ grid planner + refusals
grids = Q.plan_qdq_grid([
  { op: :conv, x: ta, y: tb, k: 3, s: 1 },
  { op: :add, a: ta, b: tb, y: ty },
  { op: :maxpool, x: ty, y: ty }
])
check(grids.size == 3 && grids[0][:rows_in] == 3382 && grids[1][:cb] == 2, "plan_qdq_grid")
check_raises("bad conv group") { Q.plan_qdq_grid([{ op: :conv, x: ta, y: tb, k: 3, s: 1, group: 2 }]) }
check_raises("requantizing maxpool") { Q.plan_qdq_grid([{ op: :maxpool, x: ta, y: ty }]) }

# 3. dsp_graph.py graph.h emitter
gh = Q.emit_graph_h(
  calls: [
    { name: "conv0", kernel: "k0", buf_ids: [:x, :w0, :t0] },
    { name: "add0",  kernel: "k1", buf_ids: [:t0, :x, :y] }
  ],
  buf_sizes: { x: 1000, w0: 512, t0: 2048, y: 1000 },
  const_offsets: { w0: 0 },
  input_id: :x,
  output_id: :y,
  blob_bytes: 512,
  vtcm_kb: 256
)
check(gh.include?("#define G_NBUF 4"), "G_NBUF")
check(gh.include?("#define G_INPUT 0"), "G_INPUT")
check(gh.include?("#define G_OUTPUT 3"), "G_OUTPUT")
check(gh.include?("#define G_VTCM_KB 256"), "G_VTCM_KB")
check(gh.include?("static const unsigned G_BYTES[G_NBUF] = {1152, 640, 2176, 1152};"), "G_BYTES")
check(gh.include?("static const int G_OFF[G_NBUF] = {-1, 0, -1, -1};"), "G_OFF")
check(gh.include?("k0(B[0], B[1], B[2]); G_PROF(1);"), "g_run call 1")

sim = Q.emit_sim_main(input_bytes: 150_528, output_bytes: 4000)
check(sim.include?("#define INPUT_BYTES 150528") && sim.include?("#define OUTPUT_BYTES 4000"), "sim_main sizes")
check(sim.include?("__hmx_vtcm") && sim.include?("1u << 26") && sim.include?("hexagon_sim_read_pcycles"), "sim_main VTCM/SSR/pcycles")

# 5. qfloat prelude & HMX QDQ requantization (hmxsim_rq.py)
check(Q::QFLOAT_EXP2_POLY.size == 6 && Q::QFLOAT_PRELUDE.include?("V6_vadd_qf32_128B"), "qfloat prelude")
# Exact .5 tie: acc=128, bias=0, m=2^-8 => v=0.5 -> rne(0.5)=0 + 131 = 131; acc=384 => v=1.5 -> rne(1.5)=2 + 131 = 133
check(Q.qdq_requant_ref(128, 0, 2.0**-8, 131, 0) == 131, "qdq_requant_ref tie to even 0.5 -> 0")
check(Q.qdq_requant_ref(384, 0, 2.0**-8, 131, 0) == 133, "qdq_requant_ref tie to even 1.5 -> 2")
check(Q.qdq_requant_ref(-100_000, 0, 0.01, 131, 131) == 131, "qdq_requant_ref relu clamp")
rq_c = Q.emit_qdq_requant_c(zy: 131, lo: 131)
check(rq_c.include?("nfc_qdq_requant") && rq_c.include?("__builtin_nearbyintf"), "emit_qdq_requant_c")

# 6. QLinearAdd reference & C kernel + 32-ch ring pad
check(Q.qlinear_add_ref(100, 200, ra, rb, fixed) == 162, "qlinear_add_ref")
check(Q.qlinear_add_ref(255, 255, 1.0, 1.0, 10.0) == 255, "qlinear_add_ref clamp hi")
qadd_c = Q.emit_qlinear_add_c(ra: ra, rb: rb, fixed: fixed)
check(qadd_c.include?("nfc_qlinear_add") && qadd_c.include?("__builtin_nearbyintf"), "emit_qlinear_add_c")
ring_c = Q.emit_qdq_ring_pad_c
check(ring_c.include?("nfc_qdq_ring_pad") && ring_c.include?("((r + 1) * wp + 1) * 32"), "emit_qdq_ring_pad_c")

puts "#{$checks} checks passed"
