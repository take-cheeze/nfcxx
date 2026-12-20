#include "nfcast_tjs.hpp"
#include "nfcast_tjs_lex.hpp"
#include "nfcast_tjs_parse.hpp"
#include "nfcast_tjs_compile.hpp"
#include "nfcast_tjs_vm.hpp"
#include <cstdio>
#include <string>
#include <fstream>

static void check(const char* name, const std::string& got, const std::string& want) {
  if (got == want) printf("  OK  %s\n", name);
  else printf("  FAIL %s: got=%s want=%s\n", name, got.c_str(), want.c_str());
}

int main() {
  {
    std::ofstream f("/tmp/sub.tjs");
    f << "var sub_var = 99;\n";
    f.close();
  }
  const char* src = R"SRC(
Scripts.execStorage("/tmp/sub.tjs");
var x = sub_var;
class Foo { var x; function Foo(v) { this.x = v; } function finalize() { } }
var o = new Foo(42);
invalidate o;
var r = o.x;

class Base { function Base() { } }
class Derived extends Base { function Derived() { super.Base(); } }
var di = new Derived();
var inst_d = di instanceof "Derived";
var inst_b = di instanceof "Base";
var inst_o = di instanceof "Object";
var inst_n = di instanceof "Number";

function fctx() { return this.v; }
var octx = %["v", 7];
var gctx = fctx incontextof octx;
var rctx = gctx();

var dobj = %["a", 1, "b", 2, "c", 3];
delete dobj["b"];
var del_count = 0;
var del_has_b = 0;

var typeof_fn = typeof fctx;
var typeof_num = typeof 1;
var arr = [1,2,3,4];
var sum_for = 0;
for (var i = 0; i < arr.count; i++) { sum_for += arr[i]; }
var sum_in = 0;
for (var k in %["a",1,"b",2]) { sum_in += 1; }
var sum_of = 0;
for (var v of [10,20,30]) { sum_of += v; }
var brk = 0;
for (var j = 0; j < 10; j++) { if (j == 3) break; brk++; }
var cont = 0;
for (var m = 0; m < 5; m++) { if (m == 2) continue; cont++; }
var has_a = "a" in %["a",1];
var has_z = "z" in %["a",1];

function add(a, b = 10) { return a + b; }
var def1 = add(1);
var def2 = add(1, 2);
)SRC";
  nfcast::tjs::run_source(src);
  auto g = nfcast::tjs::last_global_scope;
  auto get = [&](const char* name) { return g ? g->get(name) : nfcast::tjs::Value::nil(); };
  auto dobj = get("dobj");
  std::string dcount = "0";
  std::string hasb = "false";
  if (dobj.tag == nfcast::tjs::VT_OBJ && dobj.o) {
    dcount = std::to_string(dobj.o->size());
    hasb = dobj.o->has("b") ? "true" : "false";
  }
  check("execStorage sub_var", get("sub_var").to_str(), "99");
  check("execStorage x", get("x").to_str(), "99");
  check("invalidate preserves field", get("r").to_str(), "42");
  check("instanceof Derived", get("inst_d").to_str(), "true");
  check("instanceof Base (inheritance)", get("inst_b").to_str(), "true");
  check("instanceof Object", get("inst_o").to_str(), "true");
  check("instanceof Number false", get("inst_n").to_str(), "false");
  check("incontextof binds this", get("rctx").to_str(), "7");
  check("delete dict size", dcount, "2");
  check("delete dict removed key", hasb, "false");
  check("typeof function", get("typeof_fn").to_str(), "function");
  check("typeof number", get("typeof_num").to_str(), "number");
  check("for loop sum", get("sum_for").to_str(), "10");
  check("for..in count keys", get("sum_in").to_str(), "2");
  check("for..of sum values", get("sum_of").to_str(), "60");
  check("break", get("brk").to_str(), "3");
  check("continue", get("cont").to_str(), "4");
  check("in operator true", get("has_a").to_str(), "true");
  check("in operator false", get("has_z").to_str(), "false");
  check("default param used", get("def1").to_str(), "11");
  check("default param overridden", get("def2").to_str(), "3");
  printf("nfcast-tjs OK\n");
  return 0;
}
