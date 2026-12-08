#!/usr/bin/env ruby
# frozen_string_literal: true
require_relative "../../../scripts/uopgen/targets/axera_policy"

AP = UopGen::AxeraPolicy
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
  rescue AP::Error
    raised = true
  end
  abort "FAIL: expected UopGen::AxeraPolicy::Error (#{msg})" unless raised
end

# 1. TemplateKey JSON roundtrip + equality
k = AP::TemplateKey.new(op: "Gather", shapes: [[1, 1, 4, 16]], attrs: { "indices" => 8, "axis" => 3 })
k2 = AP::TemplateKey.from_h(k.to_h)
check(k == k2 && k.hash == k2.hash && k.attr("indices") == 8, "TemplateKey roundtrip")

# 2. axera_weight_dtype & validate_weight_choice
check(AP.axera_weight_dtype("int8") == "s8" && AP.axera_weight_dtype("int4") == "s4", "weight dtype aliases")
check(AP.axera_weight_dtype("__bf16") == "bf16" && AP.axera_weight_dtype("fp8e4m3") == "fp8_e4m3", "tinygrad dtype aliases")
check_raises("unknown dtype") { AP.axera_weight_dtype("uint8") }
check(AP.validate_weight_choice("llm_build", "Linear", "s4", w_shape: [64, 256]) == "s4", "valid llm_build s4")
check_raises("unaligned out_features") { AP.validate_weight_choice("llm_build", "Linear", "s4", w_shape: [30, 256]) }
check_raises("unvalidated in_features") { AP.validate_weight_choice("llm_build", "Linear", "fp16", w_shape: [64, 2048]) }

# 3. QuantPolicy + choose_weight_dtype ("auto")
rng = Random.new(42)
rows = Array.new(32) { Array.new(256) { (rng.rand - 0.5) * 2.0 } }
dt_loose = AP.choose_weight_dtype(rows, error_budget: 0.15, path: "llm_build")
check(dt_loose == "s4", "loose error budget chooses s4 (smallest)")
dt_tight = AP.choose_weight_dtype(rows, error_budget: 0.01, path: "llm_build")
check(dt_tight == "s8", "tight error budget chooses s8")
dt_ultra = AP.choose_weight_dtype(rows, error_budget: 1e-3, path: "llm_build")
check(dt_ultra == "fp16", "ultra-tight error budget chooses fp16")

pol = AP::QuantPolicy.new(default: "auto", path: "llm_build", overrides: { "lm_head" => "s8" }, error_budget: 0.15)
check(pol.resolve("MatMul", rows: rows, node: "layer0") == "s4", "QuantPolicy auto -> s4")
check(pol.resolve("MatMul", rows: rows, node: "lm_head") == "s8", "QuantPolicy override -> s8")
check(AP::QuantPolicy.from_h(pol.to_h).to_h == pol.to_h, "QuantPolicy JSON roundtrip")
check_raises("auto without error_budget") { AP::QuantPolicy.new(default: "auto", path: "llm_build") }

# 4. weight_dtype_for_record
r_init = { "op" => "MatMul", "name" => "lm_head", "attrs" => { "weight_source" => "initializer", "w" => [256, 64] } }
res_init = AP.weight_dtype_for_record(r_init, pol)
check(res_init[:weight_dtype] == "s8" && res_init[:note] == "validated", "weight_dtype_for_record initializer")

r_dyn = { "op" => "Conv", "name" => "c0", "attrs" => { "weight_source" => "graph_input" } }
res_dyn = AP.weight_dtype_for_record(r_dyn, pol)
check(res_dyn[:weight_dtype].nil? && res_dyn[:note].include?("runtime tensor"), "weight_dtype_for_record graph_input")

# 5. Edit / EditSet validation & JSON roundtrip
e_gather = AP.edit_from_h({ "type" => "gather_indices", "indices" => [0, 1, 2, 3, 4, 5, 6, 7] })
check(AP::EditSet.new([e_gather]).validate_all(k, "gather"), "EditSet gather valid")
check_raises("gather OOB index") { AP::GatherIndexEdit.new([0, 1, 2, 3, 4, 5, 6, 16]).validate(k, "gather") }
check_raises("empty EditSet") { AP::EditSet.new([]).validate_all(k, "gather") }

e_ew = AP.edit_from_h({ "type" => "elementwise_scales", "scales" => { "x" => 0.1, "y" => 0.2 } })
check(e_ew.validate(k, "elementwise") && e_ew.to_h["type"] == "elementwise_scales", "ElementwiseScaleEdit")

puts "tests/uop/axera/test_policy.rb: #{$checks} checks passed"
