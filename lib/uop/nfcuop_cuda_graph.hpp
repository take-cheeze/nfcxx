// A graph with custom operators on an NVIDIA GPU: the steps of plan_steps (nfcuop_custom.hpp), where the ONNX operators of a step are
// render_cuda's kernels and a custom node is a kernel written by hand, or a launch of the caller's own.
//
//   hir::register_custom_op("my", "Sort", {infer, eval, {}});
//   register_cuda_op("my", "Sort", [](const CudaNode& n) { return CudaCustom{source, "sort_entry"}; });
//   auto m = CudaGraph::compile(g, {out});
//   m->run_buffers({x_ptr}, {out_ptr}, stream);     // or m->run({{"x", array}})
//
// See docs/notes/uop-custom-ops.md.
#pragma once
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "nfcuop_cuda.hpp"
#include "nfcuop_custom.hpp"

namespace nfcuop {

// What a custom node is given to choose its kernel.
struct CudaNode {
  const hir::Graph& graph;
  const hir::Node& node;
  std::vector<bool> half_in, half_out;   // the inputs and outputs whose buffers are fp16 (CudaGraphOptions::half)
};

// How a custom node runs: one of `entry` and `launch`. Both get the device buffers of the node's inputs, then its outputs, then its
// scratch memory (an operator's in_place output has its input's pointer), launch on the stream and return a cudaError_t.
struct CudaCustom {
  std::string source;                       // CUDA C++ after `#include <cuda_runtime.h>`: the kernels, and
  std::string entry;                        // the name in it of `cudaError_t f(void* const* buffers, cudaStream_t stream)`
  std::function<int(void* const* buffers, void* stream)> launch;
  int64_t scratch_bytes = 0;
};
using CudaCustomImpl = std::function<CudaCustom(const CudaNode&)>;
void register_cuda_op(const std::string& domain, const std::string& op, CudaCustomImpl impl);   // replaces an earlier one

// What graphs that differ little can share, or one graph at several sizes: an ONNX step that is the same operators on the same types is
// rendered once, and equal sources are compiled once. The CudaGraphs share the programs' scratch memory, so their runs must not
// overlap either. One toolchain per cache.
struct CudaGraphCache {
  struct Onnx {
    CudaProgram program;
    std::vector<int> inputs;        // for each input of the program: an index into the step's reads, or -1 - an index into `constants`
    std::vector<Array> constants;
  };
  std::map<std::string, Onnx> steps;
  std::map<std::string, std::shared_ptr<CudaModule>> modules;
};

struct CudaGraphOptions {
  std::set<std::string> half;   // Float32 values (by name) whose buffers hold fp16. An ONNX step cannot also read such a result itself.
  CudaGraphCache* cache = nullptr;
};

class CudaGraph {
 public:
  // `g` need not outlive the CudaGraph. The steps' programs are compiled side by side, equal ones once.
  static std::shared_ptr<CudaGraph> compile(const hir::Graph& g, const std::vector<int>& outputs, const CudaGraphOptions& options = {},
                                            const CudaToolchain& tc = CudaToolchain::from_env());
  // The names of the inputs that the outputs depend on, in the order that run_buffers takes them.
  const std::vector<std::string>& inputs() const { return in_names_; }
  // The caller's device buffers. An output may be given the buffer of the input that it is `in_place` of: then nothing is copied.
  // An Error when a later step still reads that input. Two runs of a CudaGraph must not overlap.
  void run_buffers(const std::vector<void*>& in, const std::vector<void*>& out, void* stream = nullptr);
  std::vector<Array> run(const std::map<std::string, Array>& feeds);
  // For each step, its operators and the median time of `iters` runs in microseconds, on the buffers of the last run().
  std::vector<std::pair<std::string, double>> step_us(int iters = 5);
  int64_t arena_bytes() const { return arena_bytes_; }
  ~CudaGraph();
  CudaGraph(const CudaGraph&) = delete;
  CudaGraph& operator=(const CudaGraph&) = delete;

 private:
  CudaGraph() {}
  struct Buf { char kind; int64_t at; };   // 'i' input, 'o' output, 'a' offset in the arena, 'c' constant
  struct Info { std::string name; DType dtype; Shape shape; bool half; int64_t bytes; };
  struct Copy { size_t arg; Buf from, to; int64_t bytes; bool late; };   // input `arg` is copied from -> to; late: something else reads `from`
  struct Step {
    std::string label;
    std::shared_ptr<CudaModule> module;
    std::function<int(void* const*, void*)> launch;
    std::vector<Buf> in, out;
    std::vector<Copy> copies;
    void* scratch = nullptr;   // for `launch`; a module has its own
  };
  void* at(const Buf& b, const std::vector<void*>& in, const std::vector<void*>& out) const;
  void run_step(const Step& s, const std::vector<void*>& in, const std::vector<void*>& out, void* stream);
  std::vector<Step> steps_;
  std::vector<std::string> in_names_;
  std::vector<Info> ins_, outs_;
  std::vector<void*> constants_, own_in_, own_out_;
  std::shared_ptr<CudaModule> mem_;   // any module: the memory calls
  void* arena_ = nullptr;
  int64_t arena_bytes_ = 0;
};

}  // namespace nfcuop
