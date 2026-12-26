// nfcuop CUDA rendering: UOp graphs to a CUDA C++ file, compiled by nfcxx (or nvcc) and run on an NVIDIA GPU.
//
//   nfcuop::CudaProgram p = nfcuop::render_cuda({root});   // the .cu source and the kernels, in order
//   auto m = nfcuop::CudaModule::compile(p);               // compiler, link with libcudart, dlopen
//   std::vector<nfcuop::Array> out = m->run({{"x", arr}});  // inputs by Var name
//
// The program is render_opencl's without XMX: the same choice of stored nodes, the same element expressions, the intermediates
// in one arena buffer at the planner's offsets. The kernels differ:
//   - elementwise nodes of one shape that read each other or a common buffer are one kernel, which stores only what another
//     kernel reads; a node of a few operations on at most two loads is computed again where it is read;
//   - every load of a kernel is made once, whatever reads it (the taps of a stencil written as shifted copies: Pad of a Shrink);
//   - a Float32 reduction along the contiguous axis, at least 64 long, has a warp of 32 lanes per output, and so has a
//     softmax's row. Their sums are 32 partial sums, not the interpreter's order; every other Float32 + - * / sqrt gives the
//     interpreter's bits (the program is compiled with contraction off, unless CudaOptions::fast).
// A matmul is a reduction; the tensor cores' product is a custom operator (nfcuop_tensor_core.hpp). Static shapes only. See docs/notes/uop-cuda.md.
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

struct CudaOptions {
  // Float32 inputs given, and outputs (indices into the roots) stored, as fp16: CInput::half and COutput::half are then 'h'.
  // An output must be computed, given once and read by nothing else.
  std::set<std::string> half_inputs;
  std::set<int> half_outputs;
};

struct CudaKernel {
  std::string name;        // k<index>
  std::string label;       // what it computes: "ReduceSum float32[2, 1] [warp]"
  std::vector<int> args;   // buffer indices: inputs, outputs, arena
  int64_t blocks = 1;
  int threads = 1;         // per block
};

struct CudaProgram {
  // One .cu file: the kernels, and `extern "C" int nfcuop_cuda_kernel(int k, void* const* buffers, void* stream)`, which
  // launches kernel k and returns the cudaError_t.
  std::string source;
  std::vector<CInput> inputs;     // sorted by name; buffer index = position
  std::vector<COutput> outputs;   // buffer index = inputs.size() + position
  int64_t arena_bytes = 0;        // the intermediates' buffer; buffer index = inputs.size() + outputs.size()
  std::vector<CudaKernel> kernels;
  std::vector<std::pair<int, int>> copies;   // (from output, to output): an output given twice is copied after the kernels
  int temporaries = 0;
};

// Throws Error for a graph with symbols, or for an op the C renderer refuses.
CudaProgram render_cuda(const std::vector<const UOp*>& roots, const CudaOptions& options = {});

// How a CudaModule is compiled. from_env: $NFCUOP_CUDA_CC (a command that takes nvcc's flags; default scripts/nfcxx-cuda under
// $NFCXX_ROOT, else the current directory), $CUDA_HOME (default /usr/local/cuda), $NFCUOP_CUDA_ARCH (default: the GPU's, sm_NN).
// With $NFCUOP_CUDA_CACHE, a directory, compiled programs are kept there and used again; empty it when the compiler itself changes.
//
// With NFCXX_CUDA_TARGET=vulkan the same programs run on a Vulkan device (docs/notes/cuda-vulkan.md; $NFCXX_VK_DEVICE says which):
// `cc` is then nfcxx itself, no toolkit is used, `arch` is "vulkan", and the module's runtime is nfcxx's build/libnfcxx_cudart_vk.so.
// An application must use that library too, not a copy of the runtime of its own, for its pointers to be the module's.
struct CudaToolchain {
  std::string cc, cuda_home, arch;
  std::string root;    // nfcxx's directory ($NFCXX_ROOT, else the current directory)
  bool vulkan = false;
  bool fast = false;   // -use_fast_math: contraction, approximate division and square root, subnormals flushed
  static CudaToolchain from_env();
};

// Whether there is a CUDA GPU (asked of libcuda.so.1); `why` gets the reason when not, `arch` its sm_NN. For the Vulkan target,
// whether nfcxx's runtime is built and finds a device; `arch` is then "vulkan".
bool cuda_available(std::string* why = nullptr, std::string* arch = nullptr);

// A compiled CudaProgram. It uses the CUDA runtime API of libcudart.so on device 0, so its buffers are any device pointers of
// the process and its streams any cudaStream_t.
class CudaModule {
 public:
  static std::shared_ptr<CudaModule> compile(const CudaProgram& program, const CudaToolchain& tc = CudaToolchain::from_env());
  // Launches the kernels on the caller's device buffers: in[k] for program().inputs[k], out[k] for program().outputs[k]. The
  // module's own arena holds the intermediates, so two runs of a module must not overlap (one stream, or a wait between them).
  void run_buffers(const std::vector<void*>& in, const std::vector<void*>& out, void* stream = nullptr);
  std::vector<Array> run(const std::map<std::string, Array>& feeds);
  // The median time in ms of `iters` runs on the buffers of the last run(), and each kernel's median in microseconds.
  double time_ms(int iters = 20);
  std::vector<double> kernel_us(int iters = 5);
  const CudaProgram& program() const { return prog_; }
  // The runtime's memory calls, for a caller without CUDA's headers. They throw Error.
  void* alloc(size_t bytes);
  void free(void* p);
  void write(void* device, const void* host, size_t bytes);
  void read(void* host, const void* device, size_t bytes);
  void copy(void* to, const void* from, size_t bytes, void* stream);   // on the device, in the stream's order
  void sync();
  ~CudaModule();
  CudaModule(const CudaModule&) = delete;
  CudaModule& operator=(const CudaModule&) = delete;

 private:
  CudaModule();
  static std::shared_ptr<CudaModule> load(const CudaProgram& program, const std::string& library, bool vulkan, std::string* err);
  struct Impl;
  std::unique_ptr<Impl> impl_;
  CudaProgram prog_;
};

}  // namespace nfcuop
