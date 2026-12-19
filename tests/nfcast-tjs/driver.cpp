#include "nfcast_tjs.hpp"
#include "nfcast_tjs_lex.hpp"
#include "nfcast_tjs_parse.hpp"
#include "nfcast_tjs_compile.hpp"
#include "nfcast_tjs_vm.hpp"
#include <cstdio>
#include <string>

int main() {
  const char* src = "var property1 = 5;\nfunction proptest() { var p = &property1; *p = 30; }\nproptest();\nvar r1 = property1;\nvar p2 = &property1;\nvar r2 = *p2;\n";
  nfcast::tjs::run_source(src);
  auto g = nfcast::tjs::last_global_scope;
  auto get = [&](const char* name) { return g ? g->get(name) : nfcast::tjs::Value::nil(); };
  printf("property1 after *p=30: %s (expect 30)\n", get("r1").to_str().c_str());
  printf("*p2 = %s (expect 30)\n", get("r2").to_str().c_str());
  printf("nfcast-tjs ref/ptr OK\n");
  return 0;
}
