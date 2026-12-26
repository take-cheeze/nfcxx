// A command-line driver for the nfcast engine: runs a Lua file the way `lua file.lua` does (the chunk name is the path as
// given, so error messages carry the same "path:line:"). With --stats it prints the engine's counters to stderr. With --jit-profile
// (which implies --jit) the machine code of the compiled loops is sampled while the program runs and the profile is written at the end
// (nfcast_jitprof.hpp: to stderr, or to the file NFCAST_JIT_PROFILE_OUT names; NFCAST_JIT_PROFILE=<hz> sets the rate).
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>

#include "nfcast.hpp"
#include "nfcast_jitprof.hpp"

int main(int argc, char** argv) {
  bool stats = false;
  bool jit = false;
  bool jit_profile = false;
  const char* path = nullptr;
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--stats") == 0) stats = true;
    else if (std::strcmp(argv[i], "--jit") == 0) jit = true;
    else if (std::strcmp(argv[i], "--jit-profile") == 0) jit = jit_profile = true;
    else path = argv[i];
  }
  if (!path) {
    std::fprintf(stderr, "usage: nfcast_run [--stats] [--jit] [--jit-profile] file.lua\n");
    return 2;
  }
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    std::fprintf(stderr, "nfcast_run: cannot open %s\n", path);
    return 2;
  }
  std::stringstream ss;
  ss << in.rdbuf();
  std::string code = ss.str();
  if (code.size() >= 2 && code[0] == '#') code = "--" + code;  // a shebang line
  nfcast::State S;
  S.open_libs();
  nfcast::bc_bind_stack_access(S);  // stack_get, stack_set, stack_top (for a binary chunk, tests/ast/bytecode/stack.lua)
  if (jit) {  // the machine-code tier for loops: needs the tier on (NFCAST_TIER=sync or async)
    nfcast::TierOptions o = S.tier_options();
    if (o.mode == nfcast::TierOptions::Off) {
      std::fprintf(stderr, "nfcast_run: --jit needs the tier on (NFCAST_TIER=sync or async)\n");
      return 2;
    }
    o.jit = true;
    S.enable_tier(o);
  }
  if (jit_profile) {
    const char* hz = std::getenv("NFCAST_JIT_PROFILE");
    int rate = hz ? std::atoi(hz) : 0;
    if (!nfcast::jit::prof::start(rate >= 2 ? rate : nfcast::jit::prof::kDefaultHz))
      std::fprintf(stderr, "nfcast_run: --jit-profile: the profiler is not available here (x86-64 Linux only)\n");
  }
  std::string err;
  nfcast::Closure* cl = S.load(code, path, &err);
  if (!cl) {
    std::fprintf(stderr, "lua: %s\n", err.c_str());
    return 1;
  }
  int rc = 0;
  try {
    nfcast::Rets out;
    S.call(nfcast::Value::function(cl), nullptr, 0, out);
  } catch (nfcast::Thrown& t) {
    std::string m;
    try {
      m = S.tostring(t.v);
    } catch (nfcast::Thrown&) {
      m = "(error object is not a string)";
    }
    std::fprintf(stderr, "lua: %s\n", m.c_str());
    for (const std::string& line : t.trace) std::fprintf(stderr, "\t%s\n", line.c_str());
    rc = 1;
  }
  std::fflush(stdout);
  if (stats) {
    std::fprintf(stderr, "rewrites=%llu deopts=%llu generic_ops=%llu gc_cycles=%llu inlined_sites=%llu inlined_calls=%llu inline_declined=%llu node_evals=%llu\n",
                 static_cast<unsigned long long>(S.stats.rewrites), static_cast<unsigned long long>(S.stats.deopts),
                 static_cast<unsigned long long>(S.stats.generic_ops), static_cast<unsigned long long>(S.stats.gc_cycles),
                 static_cast<unsigned long long>(S.stats.inlined_sites), static_cast<unsigned long long>(S.stats.inlined_calls),
                 static_cast<unsigned long long>(S.stats.inline_declined), static_cast<unsigned long long>(S.stats.node_evals));
    if (S.tier) {  // NFCAST_TIER=sync|async
      const nfcast::Stats& st = S.stats;
      std::fprintf(stderr,
                   "tier: compiled=%llu compiles=%llu cache_hits=%llu ineligible=%llu failed=%llu calls=%llu bailouts=%llu (guard_misses=%llu aborts=%llu)\n",
                   static_cast<unsigned long long>(st.tier_compiled), static_cast<unsigned long long>(st.tier_compiles),
                   static_cast<unsigned long long>(st.tier_cache_hits), static_cast<unsigned long long>(st.tier_ineligible),
                   static_cast<unsigned long long>(st.tier_failed), static_cast<unsigned long long>(st.tier_calls),
                   static_cast<unsigned long long>(st.tier_bailouts), static_cast<unsigned long long>(st.tier_guard_misses),
                   static_cast<unsigned long long>(st.tier_aborts));
      if (S.tier_options().route != nfcast::TierOptions::SharedObject)  // NFCAST_TIER_JIT=pathb: units compiled in process, and units it left to the driver
        std::fprintf(stderr, "tier-jit: units=%llu fallbacks=%llu upgrades=%llu\n", static_cast<unsigned long long>(st.tier_jit),
                     static_cast<unsigned long long>(st.tier_jit_fallbacks), static_cast<unsigned long long>(st.tier_jit_upgrades));
      if (S.tier_options().route == nfcast::TierOptions::Il)  // NFCAST_TIER_JIT=il: units whose IL the tier wrote, and units it left to the route above
        std::fprintf(stderr, "tier-il: il_units=%llu il_fallbacks=%llu\n", static_cast<unsigned long long>(st.tier_il),
                     static_cast<unsigned long long>(st.tier_il_fallbacks));
      std::fprintf(stderr, "tier-osr: runs=%llu bailouts=%llu ineligible=%llu\n", static_cast<unsigned long long>(st.tier_osr_runs),
                   static_cast<unsigned long long>(st.tier_osr_bailouts), static_cast<unsigned long long>(st.tier_osr_ineligible));
      std::fprintf(stderr, "tier-stores: set_int=%llu undone=%llu resumes=%llu\n", static_cast<unsigned long long>(st.tier_store_calls),
                   static_cast<unsigned long long>(st.tier_store_undone), static_cast<unsigned long long>(st.tier_osr_resumes));
      std::fprintf(stderr, "jit: jit_compiled=%llu jit_entries=%llu jit_guard_misses=%llu jit_bailouts=%llu jit_refused=%llu jit_tierups=%llu\n",
                   static_cast<unsigned long long>(st.jit_compiled), static_cast<unsigned long long>(st.jit_entries),
                   static_cast<unsigned long long>(st.jit_guard_misses), static_cast<unsigned long long>(st.jit_bailouts),
                   static_cast<unsigned long long>(st.jit_refused), static_cast<unsigned long long>(st.jit_tierups));
      std::fprintf(stderr, "jit-alloc: jit_grows=%llu jit_safepoints=%llu jit_versions=%llu\n", static_cast<unsigned long long>(st.jit_grows),
                   static_cast<unsigned long long>(st.jit_safepoints), static_cast<unsigned long long>(st.jit_versions));
    }
  }
  if (jit_profile) nfcast::jit::prof::write_report();  // stops the sampling first
  return rc;
}
