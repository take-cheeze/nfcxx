// Runs a script with the `sql` library (lib/ast/nfcast_sqlvm.hpp) and the standard library: tests/ast/sqlvm/cases/*.lua.
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>

#include "nfcast.hpp"
#include "nfcast_sqlvm.hpp"

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: driver script.lua\n");
    return 2;
  }
  std::ifstream in(argv[1], std::ios::binary);
  if (!in) {
    std::fprintf(stderr, "cannot open %s\n", argv[1]);
    return 2;
  }
  std::stringstream ss;
  ss << in.rdbuf();
  nfcast::State S;
  S.open_libs();
  nfcast::open_sql(S);
  if (const char* g = std::getenv("NFCAST_GC_STRESS")) S.gc_stress = g[0] == '1';
  std::string err;
  nfcast::Closure* chunk = S.load(ss.str(), argv[1], &err);
  if (!chunk) {
    std::fprintf(stderr, "%s\n", err.c_str());
    return 1;
  }
  try {
    nfcast::Rets out;
    S.call(nfcast::Value::function(chunk), nullptr, 0, out);
  } catch (const nfcast::Thrown& t) {
    std::fprintf(stderr, "error: %s\n", S.tostring(t.v).c_str());
    return 1;
  }
  return 0;
}
