#!/usr/bin/env ruby
# frozen_string_literal: true
require_relative "../../../scripts/uopgen/targets/axera_conv_learn"

CL = UopGen::AxeraConvLearn
$checks = 0

def check(cond, msg = "assertion failed")
  $checks += 1
  abort "FAIL: #{msg}" unless cond
end

# 1. Synthetic bit-permutation table: 2 bytes of codes (16 bits) permuted into 4 bytes of table + 1 constant byte + 1 scaffold byte
rng = Random.new(99)
perm = (0...16).to_a.shuffle(random: rng) # table bit i <- code bit perm[i]
k_samples = 20
code_samples = Array.new(k_samples) { [rng.rand(256), rng.rand(256)].pack("C*") }
table_samples = code_samples.map do |cs|
  cb = CL.unpack_bits(cs)
  tb = Array.new(32, 0)
  16.times { |i| tb[i] = cb[perm[i]] }
  8.times { |i| tb[16 + i] = (0xA5 >> i) & 1 } # constant byte 0xA5
  # byte 3 = XOR scaffold (ambiguous, not a single code bit)
  xor_b = cs.getbyte(0) ^ cs.getbyte(1)
  8.times { |i| tb[24 + i] = (xor_b >> i) & 1 }
  CL.pack_bits(tb)
end

learned = CL.learn(code_samples, table_samples)
check(learned[:origin][0, 16] == perm, "learn recovers exact bit permutation")
check(learned[:origin][16, 8].all? { |o| o == CL::CONST }, "constant byte marked CONST")
check(learned[:const][16, 8].each_with_index.sum { |b, i| b << i } == 0xA5, "constant byte value 0xA5")
check(learned[:ambiguous].all? { |i| i >= 24 }, "scaffold bits flagged ambiguous")
check(CL.collisions(code_samples, learned[:origin]).zero?, "zero collisions with k=20")

# 2. emit_table reproduces exact permuted bytes for unseen codes
new_codes = "\x3c\x71".b
emitted = CL.emit_table(table_samples[0], learned[:origin], new_codes)
check(emitted.getbyte(2) == 0xA5, "emit_table preserves constant byte")
cb_new = CL.unpack_bits(new_codes)
eb_new = CL.unpack_bits(emitted)
check(16.times.all? { |i| eb_new[i] == cb_new[perm[i]] }, "emit_table maps all 16 permuted code bits")

# 3. requant_block_with_bias + emit_conv_table
w_ch = [[0.5, -0.5], [1.0, 0.25]]
q = CL.conv_codes_and_scales(w_ch)
check(q[:codes].bytesize == 4 && (q[:scales][0] - 0.5 / 127.5).abs < 1e-6, "conv_codes_and_scales")

bias = [0.2, -0.4]
blk = CL.requant_block_with_bias([[255, 1], [255, 160]], x_scale: 0.02, x_zero: 128, y_scale: 0.05, y_zero: 120, w_scales: q[:scales], bias: bias)
check(blk.bytesize == 16, "requant_block_with_bias 2 channels = 16 bytes")
b0, _b1, m0, _m1 = blk.unpack("e4")
expected_m0 = CL.f32_round(CL.f32_round(0.02 * q[:scales][0]) / 0.05)
expected_b0 = CL.f32_round(120.0 - 128.0 * (127 - 127) * expected_m0 + 0.2 / 0.05)
check((m0 - expected_m0).abs < 1e-7 && (b0 - expected_b0).abs < 1e-4, "requant_block_with_bias math")

ref_tbl = "\x00".b * 32
origin32 = Array.new(32 * 8, CL::CONST)
32.times { |i| origin32[i] = i } # identity map for first 4 bytes
full = CL.emit_conv_table(ref_tbl, origin32, w_ch, bias, x_scale: 0.02, x_zero: 128, y_scale: 0.05, y_zero: 120, block_at: 8, block_len: 16)
check(full.byteslice(0, 4) == q[:codes] && full.byteslice(8, 16) == blk, "emit_conv_table patches weights + requant block")

puts "tests/uop/axera/test_conv_learn.rb: #{$checks} checks passed"
