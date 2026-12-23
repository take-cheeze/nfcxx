// Runs a JavaScript file on nfcast-js (tests/nfcast-js/run.sh): stdout is the program's (console.log), an uncaught
// exception goes to stderr and exits 1. NFCAST_JS_GC_STRESS=1 collects at every safe point.
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>

#include "nfcast_js.hpp"
#ifdef NFCAST_JS_AOT  // built with the output of tools/nfcast-js-aot: what registers its tables (run.sh writes it)
#include "nfcast_js_aot.hpp"
void register_aot_tables();
#endif

static bool read_file(const std::string& path, std::string& out) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  std::stringstream ss;
  ss << in.rdbuf();
  out = ss.str();
  return true;
}

// FILE.js [--as NAME] [--module PATH]: runs FILE.js as a script under NAME (what its import() calls are relative to),
// then PATH as a module. A module specifier is a path relative to the importing file.
int main(int argc, char** argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: %s FILE.js [--as NAME] [--module PATH]\n", argv[0]);
    return 2;
  }
  std::string as = argv[1], module;
  for (int i = 2; i + 1 < argc; i += 2) {
    if (std::string(argv[i]) == "--as") as = argv[i + 1];
    else if (std::string(argv[i]) == "--module") module = argv[i + 1];
  }
  std::ifstream in(argv[1], std::ios::binary);
  if (!in) {
    fprintf(stderr, "%s: cannot read %s\n", argv[0], argv[1]);
    return 2;
  }
  std::stringstream ss;
  ss << in.rdbuf();
#ifdef NFCAST_JS_AOT
  if (!getenv("NFCAST_JS_AOT_OFF")) register_aot_tables();
  if (const char* seed = getenv("NFCAST_JS_AOT_STRESS")) nfcast::js::aot_stress = static_cast<std::uint32_t>(atol(seed));
#endif
  nfcast::js::State S;
  // What test262's harness expects of its host ($262), as far as one State can give it: no other realms or agents.
  using nfcast::js::CallArgs;
  using nfcast::js::NRes;
  using nfcast::js::State;
  nfcast::js::Value host = S.object();
  S.set_global("$262", host);
  S.set(host, "global", S.global());
  S.set(host, "detachArrayBuffer", S.native("detachArrayBuffer", [](State& S, const CallArgs& a, void*) {
    if (!S.detach_buffer(a[0])) return S.error("TypeError", "detachArrayBuffer: not an ArrayBuffer");
    return NRes::ret(nfcast::js::Value::null());
  }));
  S.set(host, "evalScript", S.native("evalScript", [](State& S, const CallArgs& a, void*) {
    std::string src;
    if (!S.to_string(a[0], &src)) return NRes::err();
    nfcast::js::Result r = S.exec(src, "<evalScript>");
    if (!r.ok()) return S.raise(r.value);
    return NRes::ret(r.value);
  }));
  S.set(host, "gc", S.native("gc", [](State&, const CallArgs&, void*) { return NRes::ret(); }));
  if (const char* c_stack = getenv("NFCAST_JS_C_STACK")) S.max_c_stack = static_cast<std::size_t>(atol(c_stack));  // bytes
  const char* stress = getenv("NFCAST_JS_GC_STRESS");
  S.gc_stress = stress && *stress == '1';
  S.module_loader = [](const std::string& specifier, const std::string& referrer, std::string& name, std::string& source) {
    std::string dir = referrer.substr(0, referrer.rfind('/') == std::string::npos ? 0 : referrer.rfind('/') + 1);
    std::string path = specifier.empty() || specifier[0] == '/' ? specifier : dir + specifier;
    char* real = realpath(path.c_str(), nullptr);
    if (!real) return false;
    name = real;
    free(real);
    return read_file(name, source);
  };
  nfcast::js::Result r = S.exec(ss.str(), as);
  if (r.status != nfcast::js::Result::Error && !module.empty()) r = S.exec_module(module);
  fflush(stdout);
#ifdef NFCAST_JS_AOT
  if (getenv("NFCAST_JS_AOT_STATS")) fprintf(stderr, "aot: %d of %d functions lowered\n", nfcast::js::aot_stats.attached, nfcast::js::aot_stats.compiled);
#endif
  if (r.status == nfcast::js::Result::Error) {
    fprintf(stderr, "Uncaught %s%s%s\n%s\n", r.exc_type.c_str(), r.exc_type.empty() ? "" : ": ", r.message.c_str(), r.stack.c_str());
    return 1;
  }
  return 0;
}
