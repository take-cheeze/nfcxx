// nfcast-rb's World: several Ruby modules, compiled apart, in one runtime (docs/notes/nfcast-rb.md, "Several modules and
// run-time definitions").
//
// mrbbc lowers a closed program: its methods and blocks are numbered over the program, and one dispatcher per program
// (mrbbc_user_call, mrbbc_user_yield) runs them. A World joins modules lowered one at a time with `mrbbc_lower
// --module=METHOD_BASE,BLOCK_BASE`: each module's numbers start where the last module's ended, so they are apart in the one
// runtime, and the World routes a number to the module that has it. A later module's sends of names it does not define look
// them up at run time (the names the runtime's classes have, given to the lowerer as --native-methods), so it calls,
// reopens and subclasses what the earlier modules (or C, through the mruby compatibility layer) defined: classes, constants,
// globals and symbols are the runtime's, by name. Each module's top level runs once, when it is loaded, and its last value
// is the load's value.
//
// The host links the runtime (tests/mrbbc/runtime, exported: -rdynamic), nfcast_rb.cpp and this file, which defines the
// runtime's mrbbc_user_call and mrbbc_user_yield (so not nfcast_rb_main.cpp, which defines them for one module). The values
// are the runtime's MV (tests/mrbbc/runtime/mrbrt.h); the World keeps none of them alive for its caller: a value kept across
// runs is registered with mrbbc_gc_register.
#ifndef NFCAST_RB_WORLD_HPP
#define NFCAST_RB_WORLD_HPP

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "mrbrt.h"  // the runtime's values (tests/mrbbc/runtime, on the include path)
#include "nfcast_rb.hpp"

namespace nfcast_rb {

// What the compile step is given: the source, and where its numbers start and which names it looks up at run time.
struct CompileRequest {
  std::string source;
  std::string filename;              // the name the source goes by in messages ("(eval)" by default)
  int method_base = 0, block_base = 0;
  std::vector<std::string> extern_names;  // the methods defined outside it (sorted, no duplicates)
};

// The step from Ruby source to a module's Path B IR: mruby bytecode (mrbc_rb), then mrbbc_lower --module. A compiler
// built into the host implements it in process; PipelineCompiler runs the two as programs.
class Compiler {
 public:
  virtual ~Compiler() = default;
  // The IR of the request in *ir, or false with the reason in *err; *syntax_error says it is the source that does not parse
  // (as opposed to a construct the lowering refuses, or a tool that failed).
  virtual bool compile(const CompileRequest& req, std::string* ir, std::string* err, bool* syntax_error) = 0;
};

// The stand-in compile: `MRBC -o FILE.rite FILE.rb`, then `LOWER --module=... --native-methods=FILE.names FILE.rite` with
// the flags that make IR for the interpreter (COMPACT_IR in nfcast_rb_world.cpp), in a
// temporary directory. mrbc is a shell command (it may be `bundle exec .../mrbc_rb`), lower a path.
// IR_CACHE: with NFCAST_RB_IR_CACHE=DIR, the IR of a request is kept in DIR and a later process runs neither program for
// the same one (a game's scripts load in the same order each run). An entry is named by a digest of the request (source,
// file name, number bases, external names) and of the tools (the command, the size and time of the files it names, the
// scripts beside a bin/ one, and the lowerer). DIR is made 0700; one another user can write to is not used.
class PipelineCompiler : public Compiler {
 public:
  PipelineCompiler(std::string mrbc_command, std::string lower_path, std::string tmp_dir = "");
  bool compile(const CompileRequest& req, std::string* ir, std::string* err, bool* syntax_error) override;

 private:
  std::string mrbc_, lower_, tmp_;
  std::string cache_, tools_;  // the IR cache's directory ("" for none) and the tools' identity in its names
  int serial_ = 0;
};

// An error of a run or a compile: the class of the exception (or "SyntaxError", or "ScriptError" for a refused construct),
// its message, and the exception object when the runtime made one (nil otherwise; not kept alive by the World: the caller
// registers it to keep it past the next run).
struct RunError {
  std::string kind, message;
  bool syntax = false;   // the source does not parse
  bool compile = false;  // the compile step failed (syntax, a refused construct, or the tool)
  MV exception{};
};

class World {
 public:
  // One World per process: the runtime's calls into the modules come through it. It installs the runtime's module hook.
  explicit World(Compiler* compiler);
  ~World();
  World(const World&) = delete;
  World& operator=(const World&) = delete;
  static World* current();

  // WORLD_TIER: with NFCAST_RB_WORLD_TIER=background or sync (off by default: it runs a C compiler), each loaded module
  // gets nfcast-rb's compiled tier (nfcast_rb_tier.inc, with its NFCAST_RB_CACHE and tools). A cached object is used from
  // the module's load. Else sync compiles before its top level runs, and background compiles a module once it has run
  // NFCAST_RB_TIER_AFTER (2000) calls and loop back-edges interpreted, one such compile at a time, and switches to the
  // object when it is there. compiled_modules() is how many modules run compiled.
  std::size_t compiled_modules() const;

  // Compile SOURCE as the next module and run its top level: true with its value in *ret, false with the error. A raise
  // in the top level is an error too (the module stays loaded: what it defined before the raise stays defined). A source
  // that an earlier eval loaded, with the same external names, is not compiled again: that module's top level runs again
  // (what the compile of the same request would give, without the compile or a new module).
  bool eval(const std::string& source, MV* ret, RunError* err, const std::string& filename = "(eval)");
  // The same with IR made ahead of time, lowered with --module=method_base(),block_base() (a later IR's numbers must be past
  // this one's: next_method_base() and next_block_base() after it).
  bool load_ir(const std::string& ir, MV* ret, RunError* err);
  // AOT_MODULE: a module compiled ahead of time and linked into the host (an engine the loaded sources build on) becomes
  // the next module, and its top level runs. It is lowered with --module=next_method_base(),next_block_base() (so it passes
  // other modules' method numbers on), and compiled with its mrbbc_user_call, mrbbc_user_call_kw, mrbbc_user_yield and
  // mrb_irep_0 renamed, as the World defines the first three. methods and blocks are how many numbers it has.
  struct Compiled {
    void (*user_call)(int, MV*, MV*, MV*, long);
    void (*user_call_kw)(int, MV*, MV*, MV*, long, long);  // null when the module has none
    void (*user_yield)(MV*, const MV*, MV*, long);
    void (*entry)(MV*);
    int methods, blocks;
  };
  bool adopt(const Compiled& c, MV* ret, RunError* err);
  // The request the next eval gives its compiler (also for an IR made ahead of time).
  CompileRequest next_request(const std::string& source, const std::string& filename = "(eval)") const;
  int next_method_base() const { return method_base_; }
  int next_block_base() const { return block_base_; }

  // recv.name(*argv) from C, with the block *blk (null for none): the receiver's program (or native) method of the name,
  // else the runtime's builtin of it (through a prelude module the World compiles at the first call: __nfcast_send<N>,
  // send of the name; up to 3 arguments, 1 with a block); "call" of a Proc runs it. It runs protected: true with the
  // result, false with the error (a raise inside is caught here).
  bool call(const MV& recv, const std::string& name, const std::vector<MV>& argv, const MV* blk, MV* ret, RunError* err);
  // The same call unprotected: a raise inside goes on to the handler around it (a C function of a method uses this, as
  // mrb_funcall; the mruby compatibility layer's fallback for builtins).
  void send(const MV& recv, const char* name, long argc, const MV* args, const MV* blk, MV* ret);
  // Load the prelude now (once; send loads it at its first builtin): its __nfcast_send<N> methods, and the classes
  // ScriptError < Exception and SyntaxError < ScriptError, which the runtime does not have.
  bool load_prelude(RunError* err);

  // the runtime's entries (mrbbc_user_call, mrbbc_user_yield and the module hook come here)
  void user_call(int id, MV* ret, MV* argv, MV* blk, long argc, long kw);
  void user_yield(MV* ret, const MV* blk, MV* argv, long argc);

  // the modules loaded so far
  std::size_t module_count() const { return mods_.size(); }
  Module* module(std::size_t i) const { return mods_[i].m; }

 private:
  struct Entry {
    Module* m;
    int mlo, mhi, blo, bhi;  // its method and block numbers
    void* user_call;
    void* user_call_kw;
    void* user_yield;
    void* entry;
  };
  const Entry* by_method(int id) const;
  const Entry* by_block(long id) const;
  bool run(void* entry, MV* ret, RunError* err);
  struct Tiered;  // a module's compiled tier (WORLD_TIER)
  void tier(Module* m, const std::string& ir);
  std::vector<std::shared_ptr<Tiered>> tiered_;
  std::shared_ptr<Tiered> compiling_;  // the module whose background compile was started last

  Compiler* compiler_;
  std::vector<Entry> mods_;
  std::unordered_map<std::string, std::size_t> evaluated_;  // a request's source and external names: its module
  int method_base_ = 0, block_base_ = 0;
  bool prelude_ = false;
};

}  // namespace nfcast_rb

#endif
