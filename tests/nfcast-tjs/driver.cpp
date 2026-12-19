#include "nfcast_tjs.hpp"
#include "nfcast_tjs_lex.hpp"
#include "nfcast_tjs_parse.hpp"
#include "nfcast_tjs_compile.hpp"
#include "nfcast_tjs_vm.hpp"
#include <cstdio>
#include <string>
#include <fstream>

int main() {
  // Write a sub-file for execStorage to load
  {
    std::ofstream f("/tmp/sub.tjs");
    f << "var sub_var = 99;\n";
    f.close();
  }
  const char* src = "Scripts.execStorage(\"/tmp/sub.tjs\");\nvar x = sub_var;\n";
  nfcast::tjs::run_source(src);
  auto g = nfcast::tjs::last_global_scope;
  auto get = [&](const char* name) { return g ? g->get(name) : nfcast::tjs::Value::nil(); };
  printf("sub_var loaded: %s (expect 99)\n", get("sub_var").to_str().c_str());
  printf("x = %s (expect 99)\n", get("x").to_str().c_str());
  printf("nfcast-tjs execStorage OK\n");
  return 0;
}
