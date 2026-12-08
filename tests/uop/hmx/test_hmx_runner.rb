#!/usr/bin/env ruby
# frozen_string_literal: true
require_relative "../../../scripts/uopgen/targets/hmx_runner"

RN = UopGen::HMXRunner
$checks = 0

def check(cond, msg = "assertion failed")
  $checks += 1
  abort "FAIL: #{msg}" unless cond
end

# 1. plan_sources (1x1 s1, 3x3 s1, 3x3 s2)
s1x1 = RN.plan_sources(1, 1)
check(s1x1[:sources].empty? && s1x1[:tap_src] == [-1] && s1x1[:tap_drow] == [0], "1x1 s1 sources")

s3x3_s1 = RN.plan_sources(3, 1)
check(s3x3_s1[:sources].size == 2 && s3x3_s1[:tap_src].size == 9, "3x3 s1 has 2 shift sources (-1, +1)")
check(s3x3_s1[:tap_src][4] == -1 && s3x3_s1[:tap_drow] == [-1, -1, -1, 0, 0, 0, 1, 1, 1], "3x3 s1 center tap is input")

s3x3_s2 = RN.plan_sources(3, 2)
check(s3x3_s2[:sources].count { |s| s[:kind] == RN::RN_SRC_PHASE } == 4, "3x3 s2 builds all 4 phases")
check(s3x3_s2[:sources].any? { |s| s[:kind] == RN::RN_SRC_SHIFT && s[:c] == -1 }, "3x3 s2 has -1 shift")

# 2. VTCMAllocator liveness reuse
alloc = RN::VTCMAllocator.new
o0 = alloc.alloc(3000, 1, 0) # rounds to 4096, live [0..1]
o1 = alloc.alloc(2048, 2, 0) # at 4096, live [0..2]
o2 = alloc.alloc(4096, 3, 2) # op 0 expired (end=1 < 2), reuses 0!
check(o0 == 0 && o1 == 4096 && o2 == 0 && alloc.peak == 6144, "VTCMAllocator reuses expired gap")

# 3. Full graph plan (stride-2 conv input stays in DDR; stride-1 conv + add unify geometry)
plan = RN.plan_graph(
  tensors: [
    { c: 3, h: 28, w: 28, zp: 128, scale: 0.02 },  # t0: input
    { c: 64, h: 14, w: 14, zp: 0, scale: 0.03 },   # t1: after 3x3 s2
    { c: 64, h: 14, w: 14, zp: 0, scale: 0.03 },   # t2: after 3x3 s1
    { c: 64, h: 14, w: 14, zp: 0, scale: 0.04 }    # t3: t1 + t2
  ],
  ops: [
    { type: :conv, x: 0, y: 1, k: 3, s: 2 },
    { type: :conv, x: 1, y: 2, k: 3, s: 1 },
    { type: :add,  x: 1, x2: 2, y: 3 }
  ],
  input: 0, output: 3
)
check(plan[:input_in_ddr] && plan[:tensors][0][:off].nil?, "stride-2 graph input stays in DDR")
check(plan[:tensors][1][:g] == plan[:tensors][2][:g] && plan[:tensors][2][:g] == plan[:tensors][3][:g], "t1/t2/t3 share unified geometry")
check(plan[:vtcm_bytes] > 0 && (plan[:vtcm_bytes] % 2048).zero?, "VTCM peak aligned to 2048")

# 4. Header emitter
hdr = RN.emit_rn_model_h
check(hdr.include?("rn_model_t") && hdr.include?("RN_MAX_OPS"), "emit_rn_model_h")

puts "tests/uop/hmx/test_hmx_runner.rb: #{$checks} checks passed"
