#!/usr/bin/env ruby
# frozen_string_literal: true
require_relative "../../../scripts/uopgen/targets/axera_llm_weights"

LW = UopGen::AxeraLLMWeights
$checks = 0

def check(cond, msg = "assertion failed")
  $checks += 1
  abort "FAIL: #{msg}" unless cond
end

# 1. column_blocks & block_bytes
check(LW.column_blocks(256) == [256], "column_blocks 256")
check(LW.column_blocks(2048) == [416, 544, 544, 544], "column_blocks 2048")
check(LW.column_blocks(4096) == [288, 544, 544, 544, 544, 544, 544, 544], "column_blocks 4096")
check(LW.block_bytes("fp16", 256) == 4 * 32 * 256, "fp16 block_bytes")

# 2. Roundtrip encode_block / decode_block for s8, s4 (including multi-column-block cin=600)
rng = Random.new(123)
rows_small = Array.new(32) { Array.new(64) { (rng.rand - 0.5) * 2.0 } }
%w[s8 s4].each do |wt|
  enc = LW.encode_block(rows_small, wt)
  check(enc.bytesize == LW.block_bytes(wt, 64), "#{wt} encoded size")
  dec = LW.decode_block(enc, wt, 64)
  q_exp, sc_exp = LW.quantize_int(rows_small, wt == "s8" ? 8 : 4)
  check(dec[:q] == q_exp, "#{wt} q roundtrip")
  check(dec[:scale] == sc_exp, "#{wt} scale roundtrip")
  check(dec[:rowsum][0][0] == -q_exp[0].sum / 2.0, "#{wt} rowsum Q16.16 exact")
end

rows_wide = Array.new(32) { Array.new(600) { (rng.rand - 0.5) * 2.0 } }
enc_wide = LW.encode_block(rows_wide, "s4")
dec_wide = LW.decode_block(enc_wide, "s4", 600)
q_wide, = LW.quantize_int(rows_wide, 4)
check(enc_wide.bytesize == LW.block_bytes("s4", 600) && dec_wide[:q] == q_wide && dec_wide[:rowsum][0].size == 2, "s4 multi-col-block roundtrip")

# 3. Float types roundtrip (fp16, bf16, fp8_e4m3, fp8_e5m2)
%w[fp16 bf16 fp8_e4m3 fp8_e5m2].each do |wt|
  enc = LW.encode_block(rows_small, wt)
  dec = LW.decode_block(enc, wt, 64)
  check(enc.bytesize == 4 * 32 * 64 && dec[:values].size == 32 && dec[:values][0].size == 64, "#{wt} float block roundtrip")
  check(dec[:values][0][0] == LW.round_float_val(rows_small[0][0], wt), "#{wt} value matches round_float_val")
end

# 4. encode_matrix & dedup_blocks
mat = rows_small + rows_small
blocks = LW.encode_matrix(mat, "s8")
check(blocks.size == 2 && LW.dedup_blocks(blocks).size == 1, "dedup_blocks removes duplicate 32-row blocks")

puts "tests/uop/axera/test_llm_weights.rb: #{$checks} checks passed"
