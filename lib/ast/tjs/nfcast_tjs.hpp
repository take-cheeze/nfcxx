// nfcast-tjs: an embeddable interpreter for a TJS2 subset (docs/notes/nfcast-tjs.md).
//
// Ported from the host-CRuby TJS2 seed in rpg-maker-clone scripts/tjs2/. This is
// the skeleton (M0): it compiles and runs a trivial "hello" program. The full
// lexer, parser, compiler, VM, object model and stdlib are later milestones.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace nfcast {
namespace tjs {

struct State {
  // Opaque for now. M1 adds the lexer/parser/VM.
  State() = default;
};

// Compile and run a TJS2 source string. Returns 0 on success.
int run(State& s, std::string_view src);

} // namespace tjs
} // namespace nfcast
