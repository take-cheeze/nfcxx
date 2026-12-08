// A GC7000 program run on the inputs of a test (docs/notes/gc7000.md, "The simulator").
#pragma once
#include "shader.hpp"

namespace gc7000 {

// `shapes`: the reference's outputs, for the shape of each (how many registers a matrix varying spans).
Result simulate(const Compiled &c, const Env &env, const Result &shapes);

}  // namespace gc7000
