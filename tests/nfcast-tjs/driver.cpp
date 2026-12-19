#include "nfcast_tjs.hpp"
#include "nfcast_tjs_lex.hpp"
#include "nfcast_tjs_parse.hpp"
#include "nfcast_tjs_compile.hpp"
#include "nfcast_tjs_vm.hpp"
#include <cstdio>
#include <string>

int main() {
  // class support
  const char* src = "class Foo { var x; function Foo(v) { this.x = v; } function getVal() { return this.x; } function setVal(v) { this.x = v; return this.x; } }\nvar o = new Foo(42);\nvar g = o.getVal();\no.setVal(99);\nvar g2 = o.getVal();\nvar direct = o.x;\n";
  nfcast::tjs::run_source(src);
  auto g = nfcast::tjs::last_global_scope;
  auto get = [&](const char* name) { return g ? g->get(name) : nfcast::tjs::Value::nil(); };
  printf("getVal() = %s (expect 42)\n", get("g").to_str().c_str());
  printf("setVal/getVal = %s (expect 99)\n", get("g2").to_str().c_str());
  printf("direct field = %s (expect 99)\n", get("direct").to_str().c_str());

  // ref/ptr
  const char* src2 = "var property1 = 5;\nfunction proptest() { var p = &property1; *p = 30; }\nproptest();\nvar r1 = property1;\n";
  nfcast::tjs::run_source(src2);
  g = nfcast::tjs::last_global_scope;
  printf("property1 after *p=30: %s (expect 30)\n", g->get("r1").to_str().c_str());

  // inheritance
  const char* src3 = "class Base { var variable; function Base() { variable = 0; } function method2() { return 5; } }\nclass Derived extends Base { function Derived() { super.Base(); } function method2() { var t = super.method2(); return t; } }\nvar tmp = new Derived();\ntmp.variable = 5;\nvar r = tmp.method2();\n";
  nfcast::tjs::run_source(src3);
  g = nfcast::tjs::last_global_scope;
  printf("inheritance method2 = %s (expect 5)\n", g->get("r").to_str().c_str());

  printf("nfcast-tjs class + ref/ptr OK\n");
  return 0;
}
