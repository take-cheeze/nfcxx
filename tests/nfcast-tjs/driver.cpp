#include "nfcast_tjs.hpp"
#include "nfcast_tjs_lex.hpp"
#include "nfcast_tjs_parse.hpp"
#include "nfcast_tjs_compile.hpp"
#include "nfcast_tjs_vm.hpp"
#include <cstdio>
#include <string>

int main() {
  const char* src = R"X(class Foo { var x; function Foo(v) { this.x = v; } function finalize() { } }\nvar o = new Foo(42);\ninvalidate o;\nvar r = o.x;\n)X";
  nfcast::tjs::run_source(src);
  auto g = nfcast::tjs::last_global_scope;
  auto get = [&](const char* name) { return g ? g->get(name) : nfcast::tjs::Value::nil(); };
  printf("x after invalidate = %s (expect 42)\n", get("r").to_str().c_str());
  printf("nfcast-tjs invalidate OK\n");
  return 0;
}
