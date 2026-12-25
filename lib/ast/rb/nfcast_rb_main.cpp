// nfcast-rb's host executable: `nfcast-rb [--check] [--progname=NAME] PROGRAM.ir [ARGS...]` runs the lowered Ruby program PROGRAM.ir
// (mrbbc's Path B IR) in the interpreter, against the runtime this executable links (docs/notes/nfcast-rb.md). The runtime
// calls the module back through mrbbc_user_call and mrbbc_user_yield, defined here: they forward to the module's own
// (interpreted or compiled).
//
// The compiled tier: the same IR compiled (pathb-qbe-emit, QBE, qbe-as and ld) into a shared object kept in a cache directory
// under the digest of the IR and of the tools. A run whose object is in the cache runs compiled from its start. Otherwise the
// program starts interpreted; after NFCAST_RB_TIER_AFTER interpreted calls of module functions it starts the compile in a
// detached process, and when the object appears the module's functions run compiled from their next call; a call already
// running moves to compiled code at its next loop back-edge (on-stack replacement), or else stays interpreted to its end.
// The interpreted loop back-edges count with the calls toward the compile's start. A program that ends first leaves the
// compile running: the next run finds it cached.
//
//   NFCAST_RB_TIER=background (default) | sync (compile before the start when not cached) | off (interpret only)
//   NFCAST_RB_TIER_AFTER=N  the interpreted calls and loop back-edges before a background compile starts (default 2000;
//                          0: at once)
//   NFCAST_RB_CACHE=DIR    the cache (default ${XDG_CACHE_HOME:-~/.cache}/nfcast-rb), made 0700
//   NFCAST_RB_EMIT, QBE, NFCAST_RB_AS, CC  the tools of the compile (defaults: the repository's build/mrbbc-scripts/pathb-qbe-emit, or
//                          scripts/pathb-qbe-emit.rb on scripts/mrb.rb when that is not built, build/pathb-cg/pathb-cg, and cc)
//   NFCAST_RB_SO=PATH      run the module's functions from the shared object PATH where it defines them (no cache)
//   NFCAST_RB_SO_AFTER=N   with NFCAST_RB_SO: switch to it after N interpreted calls, not at the start (a test of the mixed
//                          run: interpreted frames below compiled ones and the other way round)
//   NFCAST_RB_OSR_AFTER=N  with NFCAST_RB_SO: switch to it after N loop back-edges in the interpreter (or N calls with
//                          NFCAST_RB_SO_AFTER, whichever comes first): the running loop moves to compiled code at once
//                          (on-stack replacement)
//   NFCAST_RB_VERBOSE=1    say on stderr when the tier compiles and when it switches
//   NFCAST_RB_PRINT_VALUE=1  print the value the program returns the way mruby's p prints it (tests/mrbbc/runtime/driver.c)
//   MRBBC_WORLD_DUMP=FILE, MRBBC_WORLD_IMAGE=FILE (with MRBBC_WORLD_DUMP_AT=ENTRY)  the world dump and the world image, taken
//                          when the entry starts (docs/notes/mrbbc-world-dump.md, mrbbc-world-image.md); interpreted only
//   MRBBC_WORLD_RESTORE=FILE  run from the world image FILE: restored, then its entry called (no boot)
//   NFCAST_RB_STATS=1      print the counts of interpreted and compiled calls, of the loop back-edges interpreted and of
//                          the on-stack replacements on stderr at exit
// --compiled-ir prints the module the tier compiles from PROGRAM.ir (the IR and its on-stack replacement entries) and exits.
// --progname=NAME makes NAME the program's $0 in place of PROGRAM.ir (scripts/mrbbc-run passes the script's name).
// --check only loads PROGRAM.ir: exit 0 when the interpreter takes it, else 2 with the reason (scripts/mrbbc-run asks first).
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

#include "nfcast_rb.hpp"
#include "nfcast_rb_tier.inc"

extern "C" {
struct MV;
extern const char* mrbbc_progname;
void mrbbc_set_args(int argc, char** argv);
void mrbbc_run(void (*body)(MV*), MV* ret);
int mrbbc_top_exited(void);
void mrbbc_print(const MV* v);
void mrbbc_world_dump_setup(const char* path, const char* at);
void mrbbc_world_enter(int id);
void mrbbc_world_enter_call(int id, const MV* argv, const MV* blk, long argc, long kw);
void mrbbc_world_image_setup(const char* path);
int mrbbc_world_start(MV* ret);
}

namespace {
nfcast_rb::Module* g_m;
using UserCall = void (*)(int, MV*, MV*, MV*, long);
using UserCallKw = void (*)(int, MV*, MV*, MV*, long, long);
using UserYield = void (*)(MV*, const MV*, MV*, long);
UserCall g_user_call;
UserCallKw g_user_call_kw;  // null when the program has no keyword dispatcher
UserYield g_user_yield;

using nfcast_rb_tier::env_or;
using nfcast_rb_tier::Tier;
using nfcast_rb_tier::verbose;
Tier g_tier;

void switch_to(const std::string& so) {
  std::string err;
  if (!nfcast_rb::use_compiled(g_m, so, &err)) {
    if (verbose()) std::fprintf(stderr, "nfcast-rb: %s: %s (interpreting)\n", so.c_str(), err.c_str());
    return;
  }
  if (verbose()) std::fprintf(stderr, "nfcast-rb: running compiled (%s)\n", so.c_str());
}

// the call hook: start the compile once the program has run long enough interpreted, then watch for the object
void tier_hook(nfcast_rb::Module* m, void*) {
  Tier& t = g_tier;
  if (!t.started) {
    nfcast_rb::Stats s = nfcast_rb::stats(m);
    if (s.interpreted_calls + s.back_edges < t.after) return;
    t.started = true;
    if (verbose()) std::fprintf(stderr, "nfcast-rb: compiling in the background (%s)\n", t.so.c_str());
    compile_detached(t);
    return;
  }
  if (access(t.so.c_str(), R_OK) == 0) {
    nfcast_rb::set_call_hook(m, 0, nullptr, nullptr);
    switch_to(t.so);
  }
}

std::string g_so_after_path;
std::uint64_t g_so_after = UINT64_MAX, g_osr_after = UINT64_MAX;
void so_after_hook(nfcast_rb::Module* m, void*) {
  nfcast_rb::Stats s = nfcast_rb::stats(m);
  if (s.interpreted_calls < g_so_after && s.back_edges < g_osr_after) return;
  nfcast_rb::set_call_hook(m, 0, nullptr, nullptr);
  switch_to(g_so_after_path);
}

void print_stats() {
  nfcast_rb::Stats s = nfcast_rb::stats(g_m);
  std::fprintf(stderr, "nfcast-rb: %llu interpreted calls, %llu compiled calls, %llu loop back-edges interpreted, %llu on-stack replacements\n",
               static_cast<unsigned long long>(s.interpreted_calls), static_cast<unsigned long long>(s.compiled_calls),
               static_cast<unsigned long long>(s.back_edges), static_cast<unsigned long long>(s.osr_entries));
}
}  // namespace

extern "C" void mrbbc_user_call(int id, MV* ret, MV* argv, MV* blk, long argc) { g_user_call(id, ret, argv, blk, argc); }
// the runtime's calls with keyword arguments (a Method#call with keywords, to_enum's): the program's dispatcher, or the keyword hash
// as the last positional argument when it has none
extern "C" void mrbbc_user_call_kw(int id, MV* ret, MV* argv, MV* blk, long argc, long kw) {
  if (g_user_call_kw) g_user_call_kw(id, ret, argv, blk, argc, kw);
  else g_user_call(id, ret, argv, blk, argc + (kw == 1 ? 1 : 0));
}
extern "C" void mrbbc_user_yield(MV* ret, const MV* blk, MV* argv, long argc) { g_user_yield(ret, blk, argv, argc); }

int main(int argc, char** argv) {
  // --progname=NAME: the program's $0 (and the name its errors start with) is NAME, not the IR's path
  const char* progname = nullptr;
  bool check = false, print_ir = false;
  for (; argc >= 2 && std::strncmp(argv[1], "--", 2) == 0; ++argv, --argc) {
    if (std::strncmp(argv[1], "--progname=", 11) == 0) progname = argv[1] + 11;
    else if (std::strcmp(argv[1], "--check") == 0) check = true;
    else if (std::strcmp(argv[1], "--compiled-ir") == 0) print_ir = true;
    else break;
  }
  if (argc < 2) {
    std::fprintf(stderr, "usage: nfcast-rb [--check] [--compiled-ir] [--progname=NAME] PROGRAM.ir [ARGS...]\n");
    return 2;
  }
  std::ifstream in(argv[1], std::ios::binary);
  if (!in) {
    std::fprintf(stderr, "nfcast-rb: cannot read %s\n", argv[1]);
    return 2;
  }
  std::stringstream text;
  text << in.rdbuf();
  std::string err;
  g_m = nfcast_rb::load(text.str(), &err);
  if (!g_m) {
    std::fprintf(stderr, "nfcast-rb: %s: %s\n", argv[1], err.c_str());
    return 2;
  }
  if (check) {
    bool ok = nfcast_rb::function_address(g_m, "mrb_irep_0") && nfcast_rb::function_address(g_m, "mrbbc_user_call") &&
              nfcast_rb::function_address(g_m, "mrbbc_user_yield");
    if (!ok) std::fprintf(stderr, "nfcast-rb: %s: not a program (no mrb_irep_0, mrbbc_user_call or mrbbc_user_yield)\n", argv[1]);
    return ok ? 0 : 2;
  }
  if (print_ir) {
    // the module the compiled tier builds from PROGRAM.ir (with the on-stack replacement entries), on stdout
    std::fwrite(text.str().data(), 1, text.str().size(), stdout);
    std::string osr = nfcast_rb::osr_ir(text.str());
    std::fwrite(osr.data(), 1, osr.size(), stdout);
    return 0;
  }
  std::string mode = env_or("NFCAST_RB_TIER", "background");
  // The world dump (docs/notes/mrbbc-world-dump.md): every method the program starts is seen by the interpreter, so it runs
  // interpreted (no compiled tier) and reports each start to the runtime, which writes the dump when the entry starts.
  // MRBBC_WORLD_IMAGE (docs/notes/mrbbc-world-image.md) writes the world image there too, with the entry's call.
  const char* wd = std::getenv("MRBBC_WORLD_DUMP");
  const char* wi = std::getenv("MRBBC_WORLD_IMAGE");
  if ((wd && *wd) || (wi && *wi)) {
    if (wi && *wi) mrbbc_world_image_setup(wi);
    mrbbc_world_dump_setup(wd, std::getenv("MRBBC_WORLD_DUMP_AT"));
    nfcast_rb::set_enter_hook(
        g_m,
        [](int id, const std::uint64_t* a, int n, void*) {
          // a method body's arguments: ret, argv, blk, argc, kw; mrbbc_lower's pass argc << 2 | kw as one (kMethodParams)
          if (n >= 5)
            mrbbc_world_enter_call(id, reinterpret_cast<const MV*>(a[1]), reinterpret_cast<const MV*>(a[2]),
                                   static_cast<long>(a[3]), static_cast<long>(a[4]));
          else if (n == 4)
            mrbbc_world_enter_call(id, reinterpret_cast<const MV*>(a[1]), reinterpret_cast<const MV*>(a[2]),
                                   static_cast<long>(a[3] >> 2), static_cast<long>(a[3] & 3));
          else
            mrbbc_world_enter(id);
        },
        nullptr);
    mode = "off";
    unsetenv("NFCAST_RB_SO");
  }
  const char* so_after = std::getenv("NFCAST_RB_SO_AFTER");
  const char* osr_after = std::getenv("NFCAST_RB_OSR_AFTER");
  if (const char* so = std::getenv("NFCAST_RB_SO"); so && *so && (so_after || osr_after)) {
    g_so_after_path = so;
    if (so_after) g_so_after = std::strtoull(so_after, nullptr, 10);
    if (osr_after) g_osr_after = std::strtoull(osr_after, nullptr, 10);
    nfcast_rb::set_call_hook(g_m, 1, so_after_hook, nullptr);
  } else if (so && *so) {
    if (!nfcast_rb::use_compiled(g_m, so, &err)) std::fprintf(stderr, "nfcast-rb: %s: %s (interpreting)\n", so, err.c_str());
  } else if (mode != "off" && nfcast_rb_tier::tier_setup(g_tier, text.str(), "/proc/self/exe")) {
    if (access(g_tier.so.c_str(), R_OK) == 0) {
      switch_to(g_tier.so);
    } else if (mode == "sync") {
      if (verbose()) std::fprintf(stderr, "nfcast-rb: compiling (%s)\n", g_tier.so.c_str());
      if (nfcast_rb_tier::compile_sync(g_tier)) switch_to(g_tier.so);
    } else if (g_tier.after == 0) {
      g_tier.started = true;
      compile_detached(g_tier);
      nfcast_rb::set_call_hook(g_m, 256, tier_hook, nullptr);
    } else {
      nfcast_rb::set_call_hook(g_m, 256, tier_hook, nullptr);
    }
  }
  auto entry = reinterpret_cast<void (*)(MV*)>(nfcast_rb::function_address(g_m, "mrb_irep_0"));
  g_user_call = reinterpret_cast<UserCall>(nfcast_rb::function_address(g_m, "mrbbc_user_call"));
  g_user_call_kw = reinterpret_cast<UserCallKw>(nfcast_rb::function_address(g_m, "mrbbc_user_call_kw"));
  g_user_yield = reinterpret_cast<UserYield>(nfcast_rb::function_address(g_m, "mrbbc_user_yield"));
  if (!entry || !g_user_call || !g_user_yield) {
    std::fprintf(stderr, "nfcast-rb: %s: not a program (no mrb_irep_0, mrbbc_user_call or mrbbc_user_yield)\n", argv[1]);
    return 2;
  }
  if (const char* st = std::getenv("NFCAST_RB_STATS"); st && *st == '1') std::atexit(print_stats);
  alignas(16) unsigned char ret[64] = {0};
  // the program sees itself as argv[1] onward: its $0 is the IR's path, or --progname's
  if (progname) argv[1] = const_cast<char*>(progname);
  mrbbc_progname = argv[1];
  mrbbc_set_args(argc - 1, argv + 1);
  // MRBBC_WORLD_RESTORE=IMAGE (docs/notes/mrbbc-world-image.md): the world from the image, then the entry, without the boot
  if ((wi && *wi) || !mrbbc_world_start(reinterpret_cast<MV*>(ret))) mrbbc_run(entry, reinterpret_cast<MV*>(ret));
  if (const char* pv = std::getenv("NFCAST_RB_PRINT_VALUE"); pv && *pv == '1' && !mrbbc_top_exited())
    mrbbc_print(reinterpret_cast<MV*>(ret));
  return 0;
}
