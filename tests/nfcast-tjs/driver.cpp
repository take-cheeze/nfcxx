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
  printf("nfcast-tjs OK\n");
  return 0;
}
