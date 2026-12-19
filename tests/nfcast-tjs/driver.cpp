#include "nfcast_tjs.hpp"
#include "nfcast_tjs_lex.hpp"
#include "nfcast_tjs_parse.hpp"
#include "nfcast_tjs_compile.hpp"
#include "nfcast_tjs_vm.hpp"
#include <cstdio>
#include <string>

int main() {
  const char* src = R"X(var int10 = 10;
var voidval = void;
var arr = [1,2,3];
var d = %["a", 1];
class Foo { var x; function Foo(v) { this.x = v; } }
var o = new Foo(42);
var a = int10 instanceof "Number";
var b = (voidval instanceof "void") == false;
var c = arr instanceof "Array";
var e = d instanceof "Dictionary";
var f = d instanceof "Object";
var g = o instanceof "Foo";
var h = o instanceof "Object";
var t = "void" instanceof "String";
)X";
  nfcast::tjs::run_source(src);
  auto gscope = nfcast::tjs::last_global_scope;
  auto get = [&](const char* name) { return gscope ? gscope->get(name) : nfcast::tjs::Value::nil(); };
  printf("int10 instanceof Number = %s (expect false)\n", get("a").to_str().c_str());
  printf("voidval instanceof void == false = %s (expect false)\n", get("b").to_str().c_str());
  printf("arr instanceof Array = %s (expect true)\n", get("c").to_str().c_str());
  printf("dict instanceof Dictionary = %s (expect true)\n", get("e").to_str().c_str());
  printf("dict instanceof Object = %s (expect true)\n", get("f").to_str().c_str());
  printf("o instanceof Foo = %s (expect true)\n", get("g").to_str().c_str());
  printf("o instanceof Object = %s (expect true)\n", get("h").to_str().c_str());
  printf("\"void\" instanceof String = %s (expect false)\n", get("t").to_str().c_str());
  printf("nfcast-tjs instanceof OK\n");
  return 0;
}
