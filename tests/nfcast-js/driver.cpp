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
