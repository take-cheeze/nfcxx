#!/usr/bin/env ruby
# frozen_string_literal: true

require_relative "../../../scripts/uopgen/targets/edgetpu"
require_relative "../../../scripts/uopgen/targets/tpu_mlir"

E = UopGen::EdgeTpu
T = UopGen::TpuMlir

$passed = 0
def check(cond, msg)
  raise "FAIL: #{msg}" unless cond

  $passed += 1
end

# === 1. Google Coral Edge TPU ===
clean_g = {
  inputs: %w[x], outputs: %w[y],
  shapes: { "x" => [1, 3, 32, 32], "y" => [1, 16, 16, 16] },
  nodes: [
    { name: "c0", op_type: "Conv", inputs: %w[x w], outputs: %w[t0] },
    { name: "r0", op_type: "Relu", inputs: %w[t0], outputs: %w[y] }
  ]
}
rep_clean = E.check_onnx_for_edgetpu(clean_g)
check(rep_clean.fully_supported? && rep_clean.errors.empty? && rep_clean.warnings.empty?, "small static Conv+Relu fully supported")

bad_g = {
  inputs: %w[x], outputs: %w[y],
  shapes: { "x" => [2, 64, 32, 32], "y" => [1, 16] }, # batch=2 (>3D leading dim > 1) + 64*32*32*2 >= 65536
  nodes: [
    { name: "g0", op_type: "Gelu", inputs: %w[x], outputs: %w[t0] },
    { name: "lr", op_type: "LeakyRelu", inputs: %w[t0], outputs: %w[y] }
  ]
}
rep_bad = E.check_onnx_for_edgetpu(bad_g)
check(rep_bad.errors.length == 1 && rep_bad.errors[0].op_type == "tensor shape", "batch>1 4D shape flagged as error")
check(rep_bad.warnings.length == 3, "large 4D activation + Gelu + LeakyRelu = 3 warnings (got #{rep_bad.warnings.length})")

tfl_rep = E.check_tflite_ops({ "CONV_2D" => 3, "RELU" => 2, "LEAKY_RELU" => 1 }, float_io: true)
check(!tfl_rep[:fully_supported] && tfl_rep[:unmapped].map(&:op) == ["LEAKY_RELU"], "check_tflite_ops flags LEAKY_RELU")

sample_log = <<~LOG
  Edge TPU Compiler version 16.0.384591198
  Number of Edge TPU subgraphs: 1
  Operator                       Count      Status
  CONV_2D                        4          Mapped to Edge TPU
  DEPTHWISE_CONV_2D              2          Mapped to Edge TPU
  SOFTMAX                        1          Operation is working on an unsupported data type
  Compilation succeeded.
LOG
parsed = E.parse_compiler_output(sample_log)
check(parsed[:num_subgraphs] == 1 && parsed[:mapped_ops] == 6 && parsed[:total_ops] == 7 && !parsed[:fully_mapped],
      "edgetpu_compiler log parsed accurately")

# === 2. Sophgo SG2002 / CV181x TPU-MLIR ===
tpu_g = {
  inputs: %w[x], outputs: %w[y],
  dtypes: { "x" => "FLOAT" },
  shapes: { "x" => [1, 3, 224, 224] }
}
in_names, in_shapes = T.validate_static_float_inputs(tpu_g)
check(in_names == ["x"] && in_shapes == [[1, 3, 224, 224]], "validate_static_float_inputs")

cmds = T.build_compile_commands(
  model_name: "m0", onnx_path: "/tmp/m.onnx", mlir_path: "/tmp/m.mlir", cvimodel_path: "/tmp/m.cvimodel",
  input_shapes: in_shapes, chip: "cv181x", quantize: "INT8", calibration_table: "/tmp/cal.tbl",
  opt: 2, do_winograd: true, matmul_perchannel: true
)
check(cmds[:transform].include?("[[1,3,224,224]]"), "model_transform input_shapes JSON")
check(cmds[:deploy].include?("--calibration_table") && cmds[:deploy].include?("--opt") && cmds[:deploy].include?("--do_winograd"),
      "model_deploy flags built")

# Missing calibration table for INT8 raises
raised = false
begin
  T.build_compile_commands(model_name: "m", onnx_path: "a", mlir_path: "b", cvimodel_path: "c", input_shapes: [[1, 3]], quantize: "INT8")
rescue ArgumentError
  raised = true
end
check(raised, "INT8 without calibration_table rejected")

runner_cmd = T.build_runner_command(remote_model: "/data/m.cvimodel", remote_input: "/data/in.npz", remote_output: "/data/out.npz", count: 5, enable_pmu: true)
check(runner_cmd.start_with?("TPU_ENABLE_PMU=1 LD_LIBRARY_PATH=/usr/bin/lib /usr/bin/model_runner"), "runner command")
check((T.parse_device_timing_s("each run takes 12.5 ms") - 0.0125).abs < 1e-9, "parse_device_timing_s")

pmu_log = <<~PMU
  cv181x_tpu_clock: 700.0Mhz, inferece_data: 4.5MB, inference_bw: 1200.0MB/s
  tdma_exe_tick: 100t, tiu_exe_tick: 200t, inference_tick: 250t
  tdma_exe_percent: 40.0%, tiu_exe_percent: 80.0%, paralellism_percent 20.0%
  tdma_exe_ms: 1.0ms, tiu_exe_ms: 2.0ms, inference_ms: 2.5ms
  cv181x_tpu_clock: 700.0Mhz, inferece_data: 4.5MB, inference_bw: 1500.0MB/s
  tdma_exe_tick: 90t, tiu_exe_tick: 180t, inference_tick: 210t
  tdma_exe_percent: 42.0%, tiu_exe_percent: 85.0%, paralellism_percent 27.0%
  tdma_exe_ms: 0.9ms, tiu_exe_ms: 1.8ms, inference_ms: 2.1ms
PMU
rows = T.parse_pmu(pmu_log)
check(rows.length == 2 && rows[1][:inference_ms] == 2.1, "parse_pmu extracts both runs")
summary = T.summarize_pmu(rows, drop_warmup: true)
check(summary[:measured_runs] == 1 && summary[:inference_ms] == 2.1 && summary[:bandwidth_mb_s] == 1500.0,
      "summarize_pmu drops warmup and takes median")

puts "tests/uop/edgetpu_tpu_mlir/test_edgetpu_tpu_mlir.rb: #{$passed} checks passed"
