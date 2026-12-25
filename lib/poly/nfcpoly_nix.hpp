// nfcpoly "nix" backend: Nix expressions, evaluated lazily by nfcast-nix (lib/ast/nix). See docs/notes/poly.md ("Nix") and
// docs/notes/nfcast-nix.md. Link nfcpoly_nix.cpp and lib/ast/nix/nfcast_nix_*.cpp (-I lib/ast/nix, C++20).
#pragma once
#include "nfcast_nix.hpp"
#include "nfcpoly.hpp"

namespace nfcpoly {

// The interpreter of the context (started if it is not yet). To use it, make it the thread's own first:
// nfcast::nix::Enter in(nix_state(ctx)).
nfcast::nix::State& nix_state(Context& ctx);
// The engine value behind a Value of the nix backend (a script value, or a plain one). It lives as long as the context.
nfcast::nix::Value& nix_value(const Value& v);
// A Value for one that was made with nix_state(ctx); it is evaluated first.
Value nix_wrap(Context& ctx, nfcast::nix::Value& v);

}  // namespace nfcpoly
