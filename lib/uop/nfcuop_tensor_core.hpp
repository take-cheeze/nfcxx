// Matrix products on NVIDIA's tensor cores as a custom operator, nfcxx::TensorCoreMatMul: C [M, N] = A [M, K] @ B [K, N], Float32 in
// and out, attribute `format`:
//   "bf16", "f16"   the operands rounded to 16 bits, 16 products an instruction
//   "tf32"          rounded to 11 significant bits, 8 products an instruction
//   "tf32x2"        each operand split into two tf32 parts, x = hi + lo, and three products summed in one chain, the small ones first:
//                   lo @ hi, hi @ lo, hi @ hi. Three times tf32's work, at nearly Float32's accuracy
// The reference evaluation is the bit-accurate model of the instruction (lib/cuda/nfcxx_tensor_core.h, Blackwell), chained as the kernel
// chains it: along K, each instruction's sum the next one's accumulator. So the interpreter says what the GPU computes, bit by bit.
//
// use_tensor_cores decides by that model, without a GPU, which MatMul nodes of a graph can be such products.
#pragma once
#include <map>
#include <string>
#include <vector>

#include "nfcuop_custom.hpp"

namespace nfcuop {

// Registers the operator (register_custom_op). The CUDA kernel is registered by register_tensor_core_cuda (nfcuop_tensor_core_cuda.cpp).
void register_tensor_core();
void register_tensor_core_cuda();

// What the model says of one MatMul: the largest |result - exact product| in units of the largest |exact product|, on the given feeds.
struct TensorCoreError {
  std::string value;                      // the MatMul's output
  double float32 = 0;                     // the MatMul as it is: Float32, each product and sum rounded
  std::map<std::string, double> format;   // each format tried
  std::string chosen;                     // "" when none is within the tolerance
};

// A copy of `g`, with the same value ids, where each MatMul of two Float32 matrices that `outputs` need is the cheapest
// TensorCoreMatMul whose error is at most `tolerance`: the better of bf16 and f16, else tf32, else tf32x2, else the MatMul. The feeds
// are samples of the inputs: the choice is as good as they are representative.
hir::Graph use_tensor_cores(const hir::Graph& g, const std::vector<int>& outputs, const std::map<std::string, Array>& feeds, double tolerance,
                            std::vector<TensorCoreError>* report = nullptr);

}  // namespace nfcuop
