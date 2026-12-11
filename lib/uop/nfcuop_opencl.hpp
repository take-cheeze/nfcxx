// nfcuop OpenCL rendering: UOp graphs to OpenCL C kernels, run on a GPU through the OpenCL ICD loader.
//
//   nfcuop::OpenCLProgram p = nfcuop::render_opencl({root});      // the OpenCL C source and the kernels, in order
//   auto m = nfcuop::OpenCLModule::build(p);                       // dlopen libOpenCL, pick the device, build
//   std::vector<nfcuop::Array> out = m->run({{"x", arr}});         // inputs by Var name
//
// The loop nests are render_c's (nfcuop_cgen.hpp): the same fusion, the same materialization and the same arena plan. Each
// loop nest is one __kernel with one work-item per element of the node it stores; a reduction loops over its reduced axes
// inside the work-item, in the interpreter's order. The intermediates live in one device buffer (the arena) at the planner's
// offsets.
//
// Matmuls on Intel XMX (OpenCLOptions::xmx). A Float32 ReduceSum over one axis of a product of two operands that are strided
// views of stored tensors (what ut::matmul, Gemm and the attention products lower to) is a GEMM: one operand varies along
// an axis M and not N, the other along N and not M, both along the reduced axis K, and the axes along which both vary are
// a batch. With xmx it becomes a DPAS kernel (cl_intel_subgroup_matrix_multiply_accumulate[_tf32]): 16-lane sub-groups,
// each computing a tile of C with tf32 (8 x 16 x 8), fp16 or bf16 (8 x 16 x 16) instructions (OpenCLOptions::matmul; the
// operands are converted from Float32 as they are loaded), fp32 accumulation. The renderer stores the base of
// each operand (the node under its movement ops) so that the kernel loads it at strides, as tinygrad's
// contiguous() before a matmul does: an RMSNorm feeding a projection is computed once, not once per output tile.
// The operands lose mantissa bits (tf32 and fp16 keep 10, bf16 7), so a matmul on XMX differs from the interpreter by about
// 1e-3 relative; everything else is computed in the same order as the interpreter (with correctly rounded division and
// square root, and contraction off), and Float32 sqrt, +, -, *, / give its bits. The other Float32 functions
// (exp2, log2, sin, ...) are OpenCL's float versions, within a few ulps; Float64 needs cl_khr_fp64.
//
// Static shapes only (the integer loops of the graph); symbols are refused.
// See docs/notes/uop-opencl.md.
#pragma once
#include <cstdint>
#include <map>
#include <set>
#include <memory>
#include <string>
#include <vector>

#include "nfcuop.hpp"
#include "nfcuop_cgen.hpp"

namespace nfcuop {

// The operands' precision of a matmul on DPAS; the accumulation is Float32 in each. TF32 keeps a 10-bit mantissa and Float32's
// range; BF16 a 7-bit mantissa and the range; FP16 a 10-bit mantissa and a range to 65504 (a larger operand is infinite).
enum class MatmulPrecision { TF32, BF16, FP16 };

struct OpenCLOptions {
  bool xmx = true;   // matmuls as DPAS kernels, when the pattern matches
  MatmulPrecision matmul = MatmulPrecision::TF32;
  // Float32 inputs the caller gives in 16 bits, in the matmul's format (fp16 or bf16; its CInput::half says which): weights
  // kept on the device in 16 bits, read with no conversion kernel. Each must be read only by 16-bit DPAS products that load
  // it with 2D block reads; render_opencl throws otherwise, and for TF32 or no XMX.
  std::set<std::string> half_inputs;
  // Outputs (indices into the roots) stored in 16 bits, in the matmul's format, rounded to nearest even: a weight's 16-bit
  // copy written on the device. Each must be a Float32 node that has a kernel of its own and that no other kernel reads;
  // render_opencl throws otherwise, and for TF32 or no XMX.
  std::set<int> half_outputs;
};

// One kernel of the program, in the order they run.
struct OpenCLKernel {
  std::string name;               // the entry point: k<index>
  std::string label;              // what it computes: "ReduceSum float32[2, 1]", or "matmul[xmx] 32x64x128 (batch 2)"
  std::vector<int> args;          // buffer indices passed as its arguments, in order (see OpenCLProgram::buffer_count)
  int64_t global[3] = {1, 1, 1};  // the global size (work-items)
  int64_t local[3] = {0, 0, 0};   // the local size; 0: chosen by the driver
  bool xmx = false;               // a DPAS GEMM kernel
  double flops = 0;               // 2*M*N*K*batch for a GEMM, 0 otherwise
  bool grf256 = false;            // built with 256 registers per thread (-cl-intel-256-GRF-per-thread): a GEMM with large tiles
};

struct OpenCLProgram {
  std::string source;                 // the OpenCL C program: every kernel but the grf256 ones
  std::string source256;              // the grf256 kernels, with the same prelude (empty: none)
  std::vector<CInput> inputs;         // sorted by name; buffer index = position
  std::vector<COutput> outputs;       // buffer index = inputs.size() + position
  int64_t arena_bytes = 0;            // the intermediates' device buffer; buffer index = inputs.size() + outputs.size()
  std::vector<OpenCLKernel> kernels;
  std::vector<std::pair<int, int>> copies;   // (from output, to output): an output given twice is copied after the kernels
  int temporaries = 0;
  int xmx_kernels = 0;
  int buffer_count() const { return static_cast<int>(inputs.size() + outputs.size()) + 1; }
};

// Renders the graph of `roots`. Throws Error for a graph with symbols, or for an op the C renderer refuses.
OpenCLProgram render_opencl(const std::vector<const UOp*>& roots, const OpenCLOptions& options = {});

// The device an OpenCLModule runs on. from_env: $NFCUOP_OPENCL_LIB (default libOpenCL.so.1), $NFCUOP_OPENCL_PLATFORM (a
// substring of the platform name, default "Intel", then any platform with a GPU), $NFCUOP_OPENCL_DEVICE (the index among
// that platform's GPUs, default 0).
struct OpenCLDevice {
  std::string library = "libOpenCL.so.1";
  std::string platform = "Intel";
  int index = 0;
  static OpenCLDevice from_env();
};

// Whether an OpenCL GPU can be opened; `why` gets the reason when not. `dpas` (if given) says whether it has 16-lane DPAS
// with tf32 (what render_opencl's XMX kernels need).
bool opencl_available(std::string* why = nullptr, bool* dpas = nullptr, const OpenCLDevice& dev = OpenCLDevice::from_env());

// One device, context and in-order queue shared by several modules (OpenCLModule::build on it) and the caller's buffers, for
// a loop that keeps its tensors on the device (a training step: weights, activations and accumulators stay, the graphs run on
// them). The buffers are cl_mem handles (void*). The modules built on a context share one arena, `scratch`, grown to the
// largest: they run one at a time on the queue. Not thread safe.
class OpenCLContext {
 public:
  static std::shared_ptr<OpenCLContext> open(const OpenCLDevice& dev = OpenCLDevice::from_env());
  void* alloc(size_t bytes);
  void free(void* buf);
  void write(void* buf, const void* src, size_t bytes, size_t offset = 0);   // blocking
  void read(void* buf, void* dst, size_t bytes, size_t offset = 0);          // blocking
  void copy(void* src, void* dst, size_t bytes, size_t src_offset = 0, size_t dst_offset = 0);
  // `rows` rows of `row_bytes` each, from src (rows `src_pitch` bytes apart, from src_offset) to dst (`dst_pitch` apart, from
  // dst_offset): clEnqueueCopyBufferRect, e.g. a decode step's keys [rows, 1, head_dim] into column p of a KV cache
  void copy_rect(void* src, void* dst, size_t rows, size_t row_bytes, size_t src_offset, size_t src_pitch, size_t dst_offset,
                 size_t dst_pitch);
  void zero(void* buf, size_t bytes);
  void finish();
  void* scratch(size_t bytes);   // the shared arena, at least `bytes` long
  size_t scratch_bytes() const;
  void release_scratch();
  const std::string& device_name() const;
  ~OpenCLContext();
  OpenCLContext(const OpenCLContext&) = delete;
  OpenCLContext& operator=(const OpenCLContext&) = delete;

 private:
  friend class OpenCLModule;
  OpenCLContext();
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// A built OpenCLProgram. The device buffers are allocated once and kept: run() writes the inputs, enqueues every kernel and
// reads the outputs back. Build errors come back as an Error carrying the compiler's log.
class OpenCLModule {
 public:
  static std::shared_ptr<OpenCLModule> build(const OpenCLProgram& program, const OpenCLDevice& dev = OpenCLDevice::from_env());
  // Built on a shared context: no buffers of its own; run_buffers binds the caller's (an output may be an input's buffer when
  // each element of the output is computed from the same element of the input only, e.g. an accumulator `acc + g`).
  static std::shared_ptr<OpenCLModule> build(const OpenCLProgram& program, const std::shared_ptr<OpenCLContext>& ctx);
  // in[k]: a buffer for program().inputs[k], out[k] for program().outputs[k]; the arena is the context's scratch. Enqueues
  // the kernels; `wait` waits for them.
  void run_buffers(const std::vector<void*>& in, const std::vector<void*>& out, bool wait = false);
  std::vector<Array> run(const std::map<std::string, Array>& feeds);
  // The same on raw row-major data: in[k] for program().inputs[k], out[k] for program().outputs[k] (sized by their dtypes).
  void run_raw(const std::vector<const void*>& in, const std::vector<void*>& out);
  // The device time of each kernel of the last run, in microseconds (OpenCL event profiling), one per program().kernels.
  const std::vector<double>& kernel_us() const { return kernel_us_; }
  // Runs the kernels `iters` times on the inputs of the last run (no transfers) and returns the median wall time in ms.
  double time_ms(int iters = 5);
  const OpenCLProgram& program() const { return prog_; }
  const std::string& device_name() const { return device_name_; }
  ~OpenCLModule();
  OpenCLModule(const OpenCLModule&) = delete;
  OpenCLModule& operator=(const OpenCLModule&) = delete;

 private:
  OpenCLModule();
  static std::shared_ptr<OpenCLModule> build_on(const OpenCLProgram& program, const std::shared_ptr<OpenCLContext>& ctx, bool own);
  void enqueue_all(bool profile);
  void enqueue_on(const std::vector<void*>& buffers, bool profile, bool wait);
  struct Impl;
  std::unique_ptr<Impl> impl_;
  OpenCLProgram prog_;
  std::string device_name_;
  std::vector<double> kernel_us_;
  std::vector<double> prof_us_;   // NFCUOP_OPENCL_PROFILE: each kernel's time summed over run_buffers calls
  long prof_runs_ = 0;
};

}  // namespace nfcuop
