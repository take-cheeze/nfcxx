#!/usr/bin/env ruby
# frozen_string_literal: true

require "tmpdir"
require "open3"
require_relative "../../../scripts/uopgen/targets/webgpu_codegen"
require_relative "../../../scripts/uopgen/targets/export_backends"

WG = UopGen::WebgpuCodegen
EB = UopGen::ExportBackends

$passed = 0
def check(cond, msg)
  raise "FAIL: #{msg}" unless cond

  $passed += 1
end

# === 1. WebGPU Kernel Metadata, Non-Finite Float JSON, & Single-Node Splicer ===
b0 = WG::Binding.for_tensor("x", group: 0, binding: 0, access: "read")
b1 = WG::Binding.for_intermediate("tmp0", group: 0, binding: 1, access: "read_write")
b2 = WG::Binding.for_constant([Float::INFINITY, -Float::INFINITY, Float::NAN, 1.5], group: 0, binding: 2)
step0 = WG::Step.new(wgsl: "@compute fn main() {}", entry_point: "main", dispatch: [4, 1, 1], bindings: [b0, b1, b2])
spec = WG::Spec.new(steps: [step0], intermediates: { "tmp0" => 256 })

json_str = spec.to_json
check(json_str.include?('"Infinity"') && json_str.include?('"-Infinity"') && json_str.include?('"NaN"'),
      "non-finite floats encoded as strict JSON strings")
rt_spec = WG::Spec.from_json(json_str)
cvals = rt_spec.steps[0].bindings[2].constant
check(cvals[0] == Float::INFINITY && cvals[1] == -Float::INFINITY && cvals[2].nan? && cvals[3] == 1.5,
      "WebGPU spec JSON round-trips non-finite floats")

wg_graph = {
  inputs: %w[x], outputs: %w[y],
  initializers: { "w1" => [8, 8, 3, 3], "w3d" => [8, 8, 3, 3, 3] },
  nodes: [
    { name: "c1", op_type: "Conv", inputs: %w[x w1], outputs: %w[t1] },
    { name: "c3d", op_type: "Conv", inputs: %w[t1 w3d], outputs: %w[t2] },
    { name: "res", op_type: "Add", inputs: %w[t2 t1], outputs: %w[y] } # side input t1 crosses cut!
  ]
}
WG.attach_webgpu_kernel!(wg_graph, "c3d", spec)
check(WG.list_webgpu_kernels(wg_graph).keys == ["c3d"], "attach & list_webgpu_kernels")
check(WG.read_webgpu_kernel(wg_graph, "c3d").steps[0].dispatch == [4, 1, 1], "read_webgpu_kernel")

spliced = WG.split_around_node(wg_graph, "c3d")
check(spliced.pre[:nodes].map { |n| n[:name] } == ["c1"], "pre contains upstream Conv c1")
check(spliced.post[:nodes].map { |n| n[:name] } == ["res"], "post contains downstream Add res")
check(spliced.post[:inputs].sort == %w[t1 t2], "side input t1 automatically threaded into post")

cands = WG::KernelCandidates.new(steps: [step0, step0], applied_opts: ["untuned", "UPCAST(0, 4)"], intermediates: { "tmp0" => 256 })
best = cands.pick_fastest([4.2, 1.8])
check(best[:index] == 1 && best[:opt] == "UPCAST(0, 4)", "KernelCandidates picks fastest variant")

# === 2. Tinygrad UOp DAG <-> ONNX Safe JSON Codec ===
u_c = WG::UOpNode.new(op: "CONST", dtype: "float", srcs: [], arg: { "t" => "ConstFloat", "v" => Float::INFINITY })
u_r = WG::UOpNode.new(op: "RANGE", dtype: "int", srcs: [], arg: [0, { "t" => "AxisType", "name" => "GLOBAL" }])
u_s = WG::UOpNode.new(op: "SINK", dtype: "void", srcs: [u_c, u_r], arg: { "t" => "KernelInfo", "name" => "k_conv", "axis_types" => ["GLOBAL"], "dont_use_locals" => false, "beam" => 0 })
u_graph = WG.uop_dag_to_graph(u_s)
check(u_graph[:domain] == "tinygrad.uop" && u_graph[:nodes].length == 3, "uop_dag_to_graph exports 3 UOps")
u_rt = WG.graph_to_uop_dag(u_graph)
check(u_rt.op == "SINK" && u_rt.arg["name"] == "k_conv" && u_rt.srcs[0].arg["v"] == Float::INFINITY,
      "UOp DAG round-trips faithfully")

# === 3. RustNN WebNN, Core ML, TFLite Export Op Checkers ===
check(EB::WEBNN_SUPPORTED_OPS.length == 82, "82 RustNN WebNN ops")
check(EB::COREML_SUPPORTED_OPS.length == 75, "75 Core ML ops")
check(EB::TFLITE_SUPPORTED_OPS.length == 65, "65 TFLite ops")
mix_g = { nodes: [{ op_type: "Conv" }, { op_type: "RoiAlign" }, { op_type: "DeformConv" }] }
check(EB.find_unsupported_webnn_ops(mix_g) == %w[DeformConv RoiAlign], "WebNN rejects RoiAlign & DeformConv")
check(EB.find_unsupported_coreml_ops(mix_g) == ["DeformConv"], "CoreML accepts RoiAlign, rejects DeformConv")
check(EB.find_unsupported_tflite_ops(mix_g) == %w[DeformConv RoiAlign], "TFLite rejects RoiAlign & DeformConv")
check(EB.coreml_saturate_i64(1 << 60) == 2_147_483_647, "CoreML int64 saturation avoids wrap")

# === 4. TensorRT 2:4 Sparsity MatMul -> Gemm Canonicalizer ===
trt_g = {
  opset: 13,
  shapes: { "x2d" => [4, 16], "x3d" => [2, 8, 16] },
  initializers: {
    "w2d" => { shape: [16, 32], dtype: "FLOAT" },
    "w3d" => { shape: [16, 64], dtype: "FLOAT" }
  },
  nodes: [
    { name: "mm2", op_type: "MatMul", inputs: %w[x2d w2d], outputs: %w[y2] },
    { name: "mm3", op_type: "MatMul", inputs: %w[x3d w3d], outputs: %w[y3] }
  ]
}
n_rew = EB.convert_matmul_to_gemm!(trt_g)
check(n_rew == 2, "both 2D and 3D MatMuls canonicalized to Gemm")
check(trt_g[:nodes][0][:op_type] == "Gemm" && trt_g[:nodes][0][:inputs] == %w[x2d w2d], "2D MatMul direct Gemm swap")
check(trt_g[:nodes].map { |n| n[:op_type] }[1..] == %w[Shape Slice Concat Reshape Gemm Reshape],
      "3D MatMul wrapped in Shape/Slice/Concat/Reshape/Gemm/Reshape scaffold")

# === 5. XNNPACK Standalone C Subgraph Generator + Host C Syntax Check ===
xnn_g = {
  inputs: %w[x], outputs: %w[y],
  shapes: { "x" => [1, 3, 8, 8], "w" => [16, 3, 3, 3], "b" => [16], "c" => [1, 16, 8, 8], "r" => [1, 16, 8, 8], "g" => [1, 16, 1, 1], "y" => [1, 16] },
  initializers: { "w" => { shape: [16, 3, 3, 3] }, "b" => { shape: [16] } },
  nodes: [
    { name: "conv", op_type: "Conv", inputs: %w[x w b], outputs: %w[c], attrs: { strides: [1, 1], pads: [1, 1, 1, 1] } },
    { name: "relu", op_type: "Relu", inputs: %w[c], outputs: %w[r] },
    { name: "gap", op_type: "GlobalAveragePool", inputs: %w[r], outputs: %w[g] },
    { name: "flat", op_type: "Flatten", inputs: %w[g], outputs: %w[y] }
  ]
}
c_src = EB.generate_xnnpack_c(xnn_g, function_prefix: "tiny_cnn")
check(c_src.include?("xnn_define_convolution_2d") && c_src.include?("xnn_define_global_average_pooling_2d"),
      "XNNPACK C codegen emits conv2d + gap")
check(c_src.include?("const size_t dims[] = { 1, 8, 8, 3 };"), "4D NCHW [1,3,8,8] emitted as NHWC [1,8,8,3]")

# Layout-unsafe 4D Flatten with H=8, W=8 rejected
bad_xnn = {
  inputs: %w[x], outputs: %w[y],
  shapes: { "x" => [1, 3, 8, 8], "y" => [1, 192] },
  nodes: [{ name: "flat", op_type: "Flatten", inputs: %w[x], outputs: %w[y] }]
}
rejected = false
begin
  EB.generate_xnnpack_c(bad_xnn)
rescue ArgumentError
  rejected = true
end
check(rejected, "XNNPACK codegen rejects layout-unsafe 4D Flatten (H=8, W=8)")

# Verify emitted C compiles cleanly against a minimal xnnpack.h API stub with -Wall -Wextra -Werror
cc = %w[clang gcc].find { |c| system("which #{c} >/dev/null 2>&1") }
check(!cc.nil?, "C compiler available for XNNPACK syntax check")
Dir.mktmpdir do |dir|
  File.write(File.join(dir, "xnnpack.h"), <<~H)
    #include <math.h>
    #include <stddef.h>
    #include <stdint.h>
    typedef void *xnn_subgraph_t;
    typedef void *xnn_runtime_t;
    enum xnn_status { xnn_status_success = 0 };
    enum xnn_datatype { xnn_datatype_fp32 = 1 };
    #define XNN_VALUE_FLAG_EXTERNAL_INPUT 1
    #define XNN_VALUE_FLAG_EXTERNAL_OUTPUT 2
    #define XNN_INVALID_VALUE_ID 0xFFFFFFFFu
    struct xnn_external_value { uint32_t id; void *data; };
    enum xnn_status xnn_create_subgraph(uint32_t, uint32_t, xnn_subgraph_t *);
    enum xnn_status xnn_define_tensor_value(xnn_subgraph_t, enum xnn_datatype, size_t, const size_t *, const void *, uint32_t, uint32_t, uint32_t *);
    enum xnn_status xnn_define_convolution_2d(xnn_subgraph_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, size_t, size_t, float, float, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
    enum xnn_status xnn_define_clamp(xnn_subgraph_t, float, float, uint32_t, uint32_t, uint32_t);
    enum xnn_status xnn_define_global_average_pooling_2d(xnn_subgraph_t, float, float, uint32_t, uint32_t, uint32_t);
    enum xnn_status xnn_define_static_reshape(xnn_subgraph_t, size_t, const size_t *, uint32_t, uint32_t, uint32_t);
    enum xnn_status xnn_create_runtime_v3(xnn_subgraph_t, void *, void *, uint32_t, xnn_runtime_t *);
    enum xnn_status xnn_setup_runtime(xnn_runtime_t, size_t, const struct xnn_external_value *);
    enum xnn_status xnn_invoke_runtime(xnn_runtime_t);
    void xnn_delete_runtime(xnn_runtime_t);
    void xnn_delete_subgraph(xnn_subgraph_t);
  H
  c_path = File.join(dir, "tiny_cnn.c")
  File.write(c_path, c_src)
  out, st = Open3.capture2e(cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-fsyntax-only", "-I", dir, c_path)
  check(st.success?, "XNNPACK generated C syntax check failed: #{out}")
end

puts "tests/uop/webgpu_exports/test_webgpu_exports.rb: #{$passed} checks passed"
