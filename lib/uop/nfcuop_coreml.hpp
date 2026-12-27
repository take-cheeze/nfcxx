// nfcuop Core ML rendering: UOp graphs to a Core ML ML Program (MIL), which Core ML runs on the Apple Neural Engine (ANE).
//
//   nfcuop::CoreMLOptions o;
//   o.weights["w"] = w;                                          // inputs that are constants of the model
//   nfcuop::CoreMLProgram p = nfcuop::render_coreml({root}, o);
//   auto m = nfcuop::CoreMLModule::build(p);                      // compiled by Core ML, for the ANE and the CPU
//   std::vector<nfcuop::Array> out = m->run({{"x", arr}});
//   for (auto& op : m->plan()) ...                                // the device Core ML chose for each operation
//
// The ANE has no public instruction set: Core ML compiles for it, and decides for each operation whether it runs there. plan()
// says what it decided; an operation the ANE does not take runs on the CPU (or the GPU, with Units::All).
//
// Float32 nodes are computed in Float16, which is what the ANE computes in (CoreMLOptions::fp16 = false keeps Float32, and the CPU
// or the GPU then runs the program). So values are rounded to 11 bits, a value above 65504 is infinite and one below 6e-8 is
// zero: the results are the interpreter's within Float16's error only.
// The ANE's own functions can be coarser (Atan: 0.03), its Round takes ties away from zero, and it turns a NaN into an infinity. A Max
// or ReduceMax over a NaN is unspecified (the interpreter skips NaN), and so is Int32 overflow (macOS 15 saturates).
//
// Float32, Int32 and Bool, at most 5 dimensions. A ReduceSum of a product is a matmul operation when each operand has the axes for
// one. Refused (Error): the other dtypes, integer division, shifts and bit operations, Acosh, Asinh, Atan2, Expm1 and Log1p, a
// graph with no input. (CoreMLOptions::ane has the functions.) Static shapes only. See docs/notes/uop-coreml.md.
#pragma once
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "nfcuop.hpp"
#include "nfcuop_cgen.hpp"

namespace nfcuop {

struct CoreMLOptions {
  bool fp16 = true;
  // For ANEModule (nfcuop_ane.hpp), where all of the program must run on the ANE: Bool inputs and outputs are Float16 too, and
  // what the ANE has no operation for, or only a coarse one, written with operations it has: Tan, Asin, Acos, Atan, Atan2, Sinh, Cosh,
  // Asinh, Acosh, Atanh, Expm1, Log1p, and the logic of Bools. Implies fp16.
  bool ane = false;
  // Weights that a matmul multiplies by, stored in 8 bits, or with `ane` in 4, with a scale for each column of the product; 16: as they are.
  // Less to read is less to wait for, and that is most of the time of a product of few rows. The error is the rounding's: on random
  // weights 1% of a product in 8 bits, 15% in 4. Weights of fewer than 4096 elements, or used in another way, stay as they are. With 4 bits
  // the program is for macOS 15 or later. Implies fp16.
  int weight_bits = 16;
  std::map<std::string, Array> weights;   // Vars by name whose values are constants of the model (Float32 ones in weight.bin)
};

struct CoreMLProgram {
  std::string model;               // the Model message (protobuf): model.mlmodel of the package
  std::string weights;             // weights/weight.bin, "" for none
  std::string text;                // the same program as MIL text, what CoreMLModule's compiled model holds (ANEModule compiles it)
  // For a program with four Float16 reductions or more, one of them a sum: the same with its sums written for the ANE, else "".
  // CoreMLModule uses it if Core ML plans it there.
  std::string ane_model, ane_text;
  std::vector<CInput> inputs;      // sorted by name, without the weights; feature in<k>
  std::vector<COutput> outputs;
  std::vector<int> features;       // output k is the feature out<features[k]>, which has the shape of the first output it is
  bool half = false;               // Float32 inputs and outputs are Float16 features
  bool ane = false;                // rendered with CoreMLOptions::ane: for ANEModule
  int operations = 0;
  int matmuls = 0;
  int windows = 0;                 // conv and max_pool operations
  int compressed = 0;              // constants in 8 or 4 bits
};

CoreMLProgram render_coreml(const std::vector<const UOp*>& roots, const CoreMLOptions& options = {});

// Whether Core ML can run a program here (macOS 13 or later); `ane`: whether the machine has a Neural Engine Core ML can use
// (known on macOS 14 and later).
bool coreml_available(std::string* why = nullptr, bool* ane = nullptr);

class CoreMLModule {
 public:
  enum class Units { CPUOnly = 0, CPUAndGPU = 1, All = 2, CPUAndANE = 3 };   // MLComputeUnits
  // Compiles up to three models for a program with an ane_model; program() has the model and the text that run.
  static std::shared_ptr<CoreMLModule> build(const CoreMLProgram& program, Units units = Units::CPUAndANE);
  std::vector<Array> run(const std::map<std::string, Array>& feeds);
  // Predictions on the inputs of the last run: the median wall time in ms.
  double time_ms(int iters = 5);
  struct Placement {
    std::string op;       // the MIL operation: "matmul"
    std::string device;   // "ANE", "GPU" or "CPU"; "" for a constant, or when Core ML does not say
  };
  // The device Core ML plans for each operation (macOS 14.4 or later; Error before).
  std::vector<Placement> plan() const;
  const CoreMLProgram& program() const { return prog_; }
  ~CoreMLModule();
  CoreMLModule(const CoreMLModule&) = delete;
  CoreMLModule& operator=(const CoreMLModule&) = delete;

 private:
  CoreMLModule();
  static std::shared_ptr<CoreMLModule> load(const CoreMLProgram& program, Units units);
  struct Impl;
  std::unique_ptr<Impl> impl_;
  CoreMLProgram prog_;
};

}  // namespace nfcuop
