// nfcast-rb: Ruby run by an interpreter first and compiled later (docs/notes/nfcast-rb.md).
//
// The interpreter runs the Path B IR that mrbbc's lowerer (tools/mrbbc) makes of a Ruby program's mruby bytecode, against
// the same runtime as the compiled program (tests/mrbbc/runtime/mrbrt.c). The interpreted and the compiled program therefore
// share their values, their builtins and their semantics: the interpreter is the lowered module, run without compiling it.
// A function of the module is a tree of nodes that evaluate themselves (nfcast's design, ast.md). The runtime's functions
// are called directly (the host executable links the runtime and exports it; dlsym finds them), and the module's functions
// the runtime calls back (mrbbc_user_call, mrbbc_user_yield, the bodies it protects) are reached through trampolines.
//
// The compiled tier (the "optimize later"): the same IR compiled through QBE into a shared object, cached on disk by the IR's
// digest. When it is loaded, each module function the interpreter calls runs its compiled body instead (the tier itself is
// in the host, nfcast_rb_main.cpp).
#ifndef NFCAST_RB_HPP
#define NFCAST_RB_HPP

#include <cstdint>
#include <string>

namespace nfcast_rb {

struct Module;

// Parse IR text (one module) and prepare it to run. Returns nullptr and sets *err on a malformed module or one that uses
// what the interpreter does not run (named in *err).
Module* load(const std::string& text, std::string* err);

// The address the C code reaches the module's function NAME at (a trampoline into the interpreter, or the compiled body), or
// nullptr when the module has no such function.
void* function_address(Module* m, const char* name);

// Use the compiled bodies of the shared object PATH (built from this module's IR) for every function it defines: later calls
// of those functions run compiled. Returns false and sets *err when it cannot be loaded.
bool use_compiled(Module* m, const std::string& path, std::string* err);

// Statistics: the number of interpreted calls of module functions, and of calls that ran a compiled body.
struct Stats {
  std::uint64_t interpreted_calls = 0, compiled_calls = 0;
};
Stats stats(Module* m);

// The hook the tier uses: called every `every` interpreted calls (0 turns it off).
void set_call_hook(Module* m, std::uint64_t every, void (*hook)(Module*, void*), void* data);

// The hook the world dump uses: called with N at each interpreted start of a method body mrb_mN (nullptr turns it off).
void set_enter_hook(Module* m, void (*hook)(int id, void*), void* data);

}  // namespace nfcast_rb

#endif
