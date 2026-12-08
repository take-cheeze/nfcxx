// GLSL (ES 1.00, 3.00, 3.10+, or desktop) to SPIR-V that spirv-opt has inlined and optimized: the front half of
// the GC7000 compiler. Runs glslang and spirv-opt ($GLSLANG and $SPIRV_OPT, else from PATH).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace gc7000 {

bool glsl_to_spirv(const std::string &src, bool frag, std::vector<uint32_t> &words, std::string &err);
// spirv-opt -O over a module glslang made
bool optimize_spirv(const std::vector<uint32_t> &in, std::vector<uint32_t> &words, std::string &err);

}  // namespace gc7000
