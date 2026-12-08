// nfcuop Axera AX650 NPU lowering: UOp graphs to ScheduleIR + first-principles npu_params/quantization.
//
//   nfcuop::AxeraSchedule s = nfcuop::plan_axera({root});
//   std::vector<uint8_t> params = nfcuop::axera_elementwise_two_input_params("Add", {1, 64, 56, 56}, sx, sz, sy);
//
// Ports the Pulsar-free AX650 codegen components from onnx-simplifier/scripts/axera/ onto nfcuop:
//   - ScheduleIR graph partitioning and 64-byte aligned arena planning (schedule_ir.py, graph_generator.py)
//   - Per-channel symmetric INT8 weight quantization (emitter.py: codes_of, llm_codes_of)
//   - DMA tile-table prediction for single-input (dma_tile_predict.py) and two-input elementwise ops
//     (add_tile_predict.py, elementwise_two_input_tile_predict.py)
//   - TENG float32 register scale encoding for Relu/Sqrt (elementwise_scale_emit.py)
//
// See docs/notes/uop-axera.md.
#pragma once
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "nfcuop.hpp"

namespace nfcuop {

struct AxeraBufferSpec {
  std::string name;
  Shape shape;
  DType dtype;
  std::string kind;  // "input", "output", "intermediate"
  int64_t nbytes = 0;
};

struct AxeraKernelSpec {
  std::string name;
  std::string chain;     // e.g. "Relu", "Add", "MatMul", "ReduceSum", "Transpose", "Reshape"
  std::vector<std::string> inputs;
  std::string output;
  std::string template_kind;
};

struct AxeraAllocation {
  std::string name;
  int64_t offset = 0;
  int64_t nbytes = 0;
  int first_kernel = 0;
  int last_kernel = 0;
};

struct AxeraSchedule {
  std::vector<AxeraBufferSpec> inputs;
  std::vector<AxeraBufferSpec> outputs;
  std::vector<AxeraKernelSpec> kernels;
  std::vector<std::pair<std::string, std::string>> dependencies;
  std::vector<AxeraAllocation> allocations;
  int64_t memory_size = 0;

  // Serializes to ScheduleIR JSON (schema_version = 1, matching scripts/axera/schedule_ir.py).
  std::string to_json() const;
};

// Plans an AX650 ScheduleIR for `roots`. Throws Error on empty roots, scalar/zero shapes,
// mismatched Var definitions, broadcast/constant two-input binary ops, or unsupported ops.
AxeraSchedule plan_axera(const std::vector<const UOp*>& roots);

// Per-output-channel symmetric INT8 quantization (emitter.py: codes_of), offset by +128 -> uint8.
// `weights` has `out_channels * inner_count` elements in row-major order (axis 0 = out_channels).
std::vector<uint8_t> axera_codes_of(const float* weights, int64_t count, int64_t out_channels);

// pulsar2 llm_build INT8 quantization (emitter.py: llm_codes_of): rows x cols, row-major.
std::vector<uint8_t> axera_llm_codes_of(const float* weights, int64_t rows, int64_t cols);

// Predicts the npu_params uint32 words for a single-input elementwise op (Relu/Sqrt) on rank-4 NCHW.
// Throws Error outside the validated domain (C == 1, non-power-of-two batch > 1, L % entries != 0).
std::vector<uint32_t> axera_relu_tile_words(const Shape& nchw, int elem_bytes = 4);

// Predicts the npu_params bytes for two-input elementwise ops ("Add", "Sub", "Mul", "Div") on rank-4 NCHW.
// Throws Error for unknown ops, non-rank-4 shapes, or N*C >= 2048.
std::vector<uint8_t> axera_elementwise_two_input_params(
    const std::string& op, const Shape& nchw, float x_scale, float z_scale, float y_scale, int elem_bytes = 4);

// Computes the little-endian float32 TENG register bytes for "Relu" (1/sx, sx) or "Sqrt" (1/sx, sx, sy).
std::vector<uint8_t> axera_elementwise_teng_floats(const std::string& op, float x_scale, float y_scale);

// Predicts the npu_params uint32 words for a tiled Transpose on an [R, C] grid of elem_bytes-wide
// elements (transpose_tiled_params.py). Throws Error outside the validated domain.
std::vector<uint32_t> axera_transpose_tile_words(int64_t r, int64_t c, int elem_bytes = 4);

// Decompresses an AX650 MCode short-unit LZ77 token stream (short_unit_codec.py: decode).
std::vector<uint8_t> axera_short_unit_decode(const std::vector<uint8_t>& stream);

// Compresses raw 8-byte MCode records into a short-unit LZ77 token stream within Pulsar2's
// native envelope (short_unit_codec.py: encode).
std::vector<uint8_t> axera_short_unit_encode(const std::vector<uint8_t>& raw);

// Parsed FlatBuffers segment from an AX650 MCode blob (mcode.py: segments / tail_tables).
struct AxeraMCodeSegment {
  size_t offset = 0;
  size_t length = 0;            // 8 * words (field 2)
  bool compressed = false;      // field 5 present
  size_t compressed_len = 0;    // field 5 value (token stream length)
};

struct AxeraMCodeManifest {
  size_t header_bytes = 0;
  size_t tail_vector = 0;
  size_t tail_padding = 0;
  std::vector<AxeraMCodeSegment> segments;  // in stream order
};

// Parses the FlatBuffers tail-table manifest of an AX650 MCode blob. Throws Error on invalid layout.
AxeraMCodeManifest axera_mcode_parse_manifest(const std::vector<uint8_t>& mcode);

// Validates structural manifest & compressed-segment invariants (empty = valid).
std::vector<std::string> axera_mcode_check_manifest(const std::vector<uint8_t>& mcode);

// Mutable builder for AX650 MCode instruction records (mcode_builder.py: MCodeProgram).
class AxeraMCodeProgram {
 public:
  AxeraMCodeProgram& verb(uint8_t verb, uint8_t field, uint8_t bank, const std::vector<uint8_t>& operand);
  AxeraMCodeProgram& short_unit(int prefix_width, const std::vector<uint8_t>& payload,
                                uint8_t tag, uint8_t reg, const std::vector<uint8_t>& extra = {});
  AxeraMCodeProgram& bare(uint8_t tag, uint8_t reg);
  AxeraMCodeProgram& raw(uint8_t byte);
  std::vector<uint8_t> encode() const;
  size_t record_count() const { return bytes_.size(); }

 private:
  std::vector<std::vector<uint8_t>> bytes_;
};

}  // namespace nfcuop
