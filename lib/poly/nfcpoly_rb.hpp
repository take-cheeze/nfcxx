// Raw access to the Ruby backend, for code that needs the mruby API next to nfcpoly. The API is the mrbbc compatibility layer
// (tests/mrbbc/runtime/mruby_compat) over the engine of scripts/setup-poly-rb.sh: the mrbbc runtime and nfcast-rb's World. Link
// nfcpoly_rb.cpp and -L build/poly-rb -lnfcrb -Wl,-rpath,<that directory>; add -I tests/mrbbc/runtime/mruby_compat
// -I tests/mrbbc/runtime -I lib/ast/rb.
//
// The layer is in its C++ exceptions mode (NFCX_MRUBY_CXX_EXCEPTION, mruby.h), as mruby built with MRB_USE_CXX_EXCEPTION is: a
// raise in C++ code is a C++ throw (nfcx_cxx_raise), mrb_funcall and mrb_yield throw what the Ruby code they run raised, and a
// method's C function may throw. Every unit of the program that includes the layer includes it this way (through this header).
#pragma once
#ifndef NFCX_MRUBY_CXX_EXCEPTION
#define NFCX_MRUBY_CXX_EXCEPTION 1
#endif
#include "mruby.h"
#include "nfcpoly.hpp"

namespace nfcpoly {

// The state of the Ruby engine (started if it is not yet). There is one per process: every Context's Ruby shares it.
mrb_state* mruby_state(Context& ctx);
// The Ruby value behind a Value that came from the Ruby backend. Valid while the Value lives.
mrb_value mruby_raw(const Value& v);

}  // namespace nfcpoly
