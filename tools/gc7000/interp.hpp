// The SPIR-V of a shader run directly: the reference a GC7000 program is compared with (docs/notes/gc7000.md).
#pragma once
#include "shader.hpp"

namespace gc7000 {

Result interpret(const spv::Module &m, const Env &env);

}  // namespace gc7000
