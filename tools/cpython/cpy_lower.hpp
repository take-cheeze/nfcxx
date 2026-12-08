// CPython 3.13 .pyc -> Path B mid-level IR text (see cpy_lower.cpp for the lowering and docs/notes/cpython-pathb.md).
#ifndef NFCXX_CPYTHON_LOWER_HPP
#define NFCXX_CPYTHON_LOWER_HPP

#include <cstdint>
#include <string>
#include <vector>

#include "cpy_marshal.hpp"

namespace cpy {

// Returns the IR module text of the module MODULE_NAME, whose .pyc image (header included) is BYTES and PYC its decoding:
// pymod_SYM runs it (SYM is module_symbol(MODULE_NAME)). Throws std::runtime_error with "refused: ..." for code that is
// not lowered.
std::string lower_module(const Pyc &pyc, const std::vector<std::uint8_t> &bytes, const std::string &module_name);

// The symbol part of a module name (pymod_SYM, pyb_SYM_K, ...).
std::string module_symbol(const std::string &module_name);

}  // namespace cpy

#endif  // NFCXX_CPYTHON_LOWER_HPP
