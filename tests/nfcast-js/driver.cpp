// Runs a JavaScript file on nfcast-js (tests/nfcast-js/run.sh): stdout is the program's (console.log), an uncaught
// exception goes to stderr and exits 1. NFCAST_JS_GC_STRESS=1 collects at every safe point.
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>

#include "nfcast_js.hpp"

int main(int argc, char** argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: %s FILE.js\n", argv[0]);
    return 2;
  }
  std::ifstream in(argv[1], std::ios::binary);
  if (!in) {
    fprintf(stderr, "%s: cannot read %s\n", argv[0], argv[1]);
    return 2;
  }
  std::stringstream ss;
  ss << in.rdbuf();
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
  const char* stress = getenv("NFCAST_JS_GC_STRESS");
  S.gc_stress = stress && *stress == '1';
  nfcast::js::Result r = S.exec(ss.str(), argv[1]);
  fflush(stdout);
  if (r.status == nfcast::js::Result::Error) {
    fprintf(stderr, "Uncaught %s%s%s\n%s\n", r.exc_type.c_str(), r.exc_type.empty() ? "" : ": ", r.message.c_str(), r.stack.c_str());
    return 1;
  }
  return 0;
}
