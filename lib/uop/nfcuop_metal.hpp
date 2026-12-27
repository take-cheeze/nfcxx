// nfcuop Metal rendering: UOp graphs to Metal Shading Language kernels, run on the GPU of a Mac.
//
//   nfcuop::MetalProgram p = nfcuop::render_metal({root});        // the source and the kernels, in order
//   auto m = nfcuop::MetalModule::build(p);                        // compiled by the Metal framework (no Xcode needed)
//   std::vector<nfcuop::Array> out = m->run({{"x", arr}});         // inputs by Var name
//
// The kernels are render_opencl's without its Intel parts: render_c's fusion, stored nodes and arena plan, one thread per
// element of the node a kernel stores. With MetalOptions::matmul, a Float32 ReduceSum of a product that is a (batched) matmul
// is a kernel of simdgroup_float8x8 products, and an attention (its softmax and both products) is one kernel; a Float32 reduction
// along one axis of at least 64 elements uses a SIMD-group per output, and a softmax one per row. Those round otherwise than the interpreter; other + - * / and sqrt give its bits (contraction and
// fast math are off), but for subnormal numbers, which a GPU may flush to zero. The other Float32 functions are Metal's.
// Bool, Int8, Int32, Int64 and Float32; Metal has no Float64 (refused). Static shapes only. See docs/notes/uop-metal.md.
#pragma once
#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "nfcuop.hpp"
#include "nfcuop_cgen.hpp"

namespace nfcuop {

struct MetalOptions {
  bool matmul = true;   // matmuls as kernels of SIMD-group matrix products, when the pattern matches
  // Matmul operands in Float16, with Float32 sums: a node that only matmuls read is stored in 16 bits, and another operand is
  // copied to 16 bits when enough products read it. Operands are rounded to 11 bits, and are infinite from 65520.
  bool fp16 = false;
  // With fp16: Float32 inputs that the caller gives in 16 bits (their CInput::half is 'h'), such as weights. Error for one that
  // is also an output, or that a product with a plain loop reads.
  std::set<std::string> half_inputs;
};

struct MetalKernel {
  std::string name;                // the function: k<index>
  std::string label;               // what it computes: "Add float32[2, 3]", "matmul[simd] 64x64x128 (batch 2)", "matmul[simd fp16] ...", "flash[simd] ..." (attention)
  std::vector<int> args;           // buffer indices, in the order of its [[buffer(k)]]: inputs, outputs, arena
  int64_t threads[3] = {1, 1, 1};  // the grid, in threads
  int64_t group[3] = {0, 0, 0};    // the threadgroup; 0: chosen by the module
  bool matmul = false;
  double flops = 0;                // 2*M*N*K*batch for a matmul, 0 otherwise
};

struct MetalProgram {
  std::string source;
  std::vector<CInput> inputs;      // sorted by name; buffer index = position
  std::vector<COutput> outputs;    // buffer index = inputs.size() + position
  int64_t arena_bytes = 0;         // the intermediates' buffer; buffer index = inputs.size() + outputs.size()
  std::vector<MetalKernel> kernels;
  std::vector<std::pair<int, int>> copies;   // (from output, to output): an output given twice
  int temporaries = 0;
  int matmuls = 0;
};

// Throws Error for a graph with a Float64 node, for one the C renderer refuses, and for a kernel of more than 31 buffers.
MetalProgram render_metal(const std::vector<const UOp*>& roots, const MetalOptions& options = {});

// Whether a program can run here: macOS with a GPU whose SIMD-groups have matrix products (Apple silicon). `why`: the reason if not.
bool metal_available(std::string* why = nullptr);

// A compiled MetalProgram with its buffers, which are kept between runs. Not thread safe.
//
// State stays on the device, as ANEModule's: `state` maps the name of an input to the number of the output that is its value in the next
// run (a KV cache and the program's new cache). The two buffers change places after each run; nothing is copied. A state starts as zeros.
// Weights need to be given once: write() them, and leave them out of the runs.
class MetalModule {
 public:
  static std::shared_ptr<MetalModule> build(const MetalProgram& program, const std::map<std::string, int>& state = {});
  // A state's input, and one that write() gave, need not be in feeds; what is there is its value from this run on. A state's output is an
  // Array without data: read().
  std::vector<Array> run(const std::map<std::string, Array>& feeds);
  // The same on raw row-major data (sized by the dtypes; Bool and Int8 are a byte, a half input is Float16): in[k] for inputs[k], out[k] for outputs[k].
  // A null input keeps what the last run or write left (a state: its new value), a null output is not read.
  void run_raw(const std::vector<const void*>& in, const std::vector<void*>& out);
  // An input's value now, as Array (a state's: what the last run made it), and a new one.
  Array read(const std::string& input) const;
  void write(const std::string& input, const Array& value);
  // Runs the kernels `iters` times on the inputs of the last run and returns the median wall time in ms. States do not advance.
  double time_ms(int iters = 5);
  // The GPU time of each kernel in microseconds, on the inputs of the last run (each kernel in a command buffer of its own).
  std::vector<double> kernel_us();
  const MetalProgram& program() const { return prog_; }
  const std::string& device_name() const { return device_name_; }
  ~MetalModule();
  MetalModule(const MetalModule&) = delete;
  MetalModule& operator=(const MetalModule&) = delete;

 private:
  MetalModule();
  size_t input(const std::string& name) const;
  void fill(size_t input, const Array& value);
  void step();
  void execute(size_t first, size_t last, bool copies, double* gpu_us);
  struct Impl;
  std::unique_ptr<Impl> impl_;
  MetalProgram prog_;
  std::string device_name_;
};

}  // namespace nfcuop
