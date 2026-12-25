// EXPERIMENTAL: render_coreml's programs run on the Apple Neural Engine without Core ML, through macOS's private
// AppleNeuralEngine.framework. CoreMLModule (nfcuop_coreml.hpp) is the supported way; nothing uses this one unless asked.
//
//   nfcuop::CoreMLOptions options;
//   options.ane = true;   // needed: written for the ANE alone
//   auto m = nfcuop::ANEModule::build(nfcuop::render_coreml({root}, options));
//   std::vector<nfcuop::Array> out = m->run({{"x", arr}});
//
// The difference: the whole program runs on the ANE, or build() throws. Core ML instead places each operation, and leaves small
// graphs and the operations the ANE lacks on the CPU. The compiler is Apple's, the one Core ML uses for the ANE; what it is given is
// the program's MIL text.
//
// Apple documents none of this and may change or remove it in any update of macOS, and the App Store refuses programs that use private
// frameworks. The classes are looked up at run time: without them, ane_available is false. See docs/notes/uop-coreml.md.
#pragma once
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "nfcuop_coreml.hpp"

namespace nfcuop {

// Whether the private framework is here in the form this file knows, with an ANE. `why`: the reason if not.
bool ane_available(std::string* why = nullptr);

// A program compiled for the ANE and loaded on it, with its buffers. Not thread safe.
class ANEModule {
 public:
  static std::shared_ptr<ANEModule> build(const CoreMLProgram& program);
  std::vector<Array> run(const std::map<std::string, Array>& feeds);
  // Runs on the inputs of the last run: the median wall time in ms, without the copies to and from the buffers.
  double time_ms(int iters = 5);
  const CoreMLProgram& program() const { return prog_; }
  ~ANEModule();
  ANEModule(const ANEModule&) = delete;
  ANEModule& operator=(const ANEModule&) = delete;

 private:
  ANEModule();
  void evaluate();
  struct Impl;
  std::unique_ptr<Impl> impl_;
  CoreMLProgram prog_;
};

}  // namespace nfcuop
