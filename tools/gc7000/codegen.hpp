// SPIR-V to GC7000: instructions and yakogl's ShcViv wiring (docs/notes/gc7000.md, "The code generator").
#pragma once
#include <string>

#include "shader.hpp"

namespace gc7000 {

// False and `why` for what is not lowered yet, by name.
bool compile(const spv::Module &m, bool frag, Compiled &out, std::string &why);

}  // namespace gc7000
