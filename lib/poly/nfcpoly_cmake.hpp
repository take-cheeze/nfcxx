// nfcpoly "cmake" backend: CMake scripts run by nfcast-cmake (lib/ast/cmake), with their async tasks. See
// docs/notes/poly.md ("CMake") and docs/notes/nfcast-cmake.md. Link nfcpoly_cmake.cpp and lib/ast/cmake/nfcast_cmake_*.cpp
// (-I lib/ast/cmake).
#pragma once
#include "nfcast_cmake.hpp"
#include "nfcpoly.hpp"

namespace nfcpoly {

// The interpreter state of the context (started if it is not yet): to add host commands, read targets and properties, run
// the tasks scripts left running (run()), or resume a task a host command suspended.
nfcast::cmake::State& cmake_state(Context& ctx);

}  // namespace nfcpoly
