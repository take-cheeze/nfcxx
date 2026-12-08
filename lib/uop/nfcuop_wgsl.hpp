// nfcuop WGSL rendering: UOp graphs to a WebGPU compute shader (WGSL), run through WebGPU (Metal on macOS, Vulkan or GL on
// Linux).
//
//   nfcuop::WgslProgram p = nfcuop::render_wgsl(root);   // the WGSL module, its buffers and its kernels
//
// What it renders (docs/notes/uop-wgsl.md): nodes of dtype Float32, Int32 and Bool, with every ALU op, Cast, ReduceSum and
// ReduceMax, and the movement ops (Reshape, Permute, Expand, Shrink, Pad, Flip). Each operation node is one kernel with its own
// storage buffer; there is no fusion, so a node is computed once and read back by its users. Var nodes are input buffers and
// Const nodes are literals (a Const root is a fill kernel; a Var root is its own input buffer, with no kernel). Int8, Int64 and
// Float64 have no WGSL type here and are refused with Error, as are an op on a dtype it is not defined for, a Bool reduction,
// and a constant shift count or divisor that WGSL rejects.
//
// The kernels run in order (WgslProgram::kernels), and each one writes its buffer. A reduce kernel starts from the first element
// of its reduced axes and goes on in row-major order, as the interpreter does (evaluate_array). Integer results are exact, and
// follow the interpreter: i32 arithmetic wraps, division truncates, shifts follow numpy's rule for out-of-range counts. Float
// results are WGSL's f32 results: WGSL does not require correctly rounded sqrt, division or transcendental functions, so a GPU
// result can differ from the interpreter; the runner compares floats within a tolerance. Max ignores a NaN operand, as the
// interpreter's does, and an f32 to i32 cast truncates, saturates and sends NaN to 0.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "nfcuop.hpp"

namespace nfcuop {

// One storage buffer of the module. Buffers are bound at group 0, binding = index in WgslProgram::buffers.
struct WgslBuffer {
  std::string name;  // the Var name for an input, "b<id>" for a node's result
  int64_t count;     // the number of elements
  bool input;
  std::string type;  // the WGSL element type: "f32" (Float32), "i32" (Int32) or "u32" (Bool, 0 or 1)
};
// One compute entry point: it fills buffers[out] for `count` elements (one invocation per element).
struct WgslKernel {
  std::string entry;              // "k<id>"
  size_t out;                     // index into buffers
  int64_t count;
  std::vector<size_t> bindings;   // the buffers the entry reads or writes (a kernel binds only these: a WebGPU stage
                                  // allows 8 storage buffers, and a graph can have more)
};
struct WgslProgram {
  std::string source;  // the WGSL module
  std::vector<WgslBuffer> buffers;
  std::vector<WgslKernel> kernels;  // in dependency order
  size_t output;                    // index of the root's buffer
  Shape shape;                      // the root's shape
};

// The WGSL module computing `root`. Throws Error on anything it does not render.
WgslProgram render_wgsl(const UOp* root);

}  // namespace nfcuop
