#include "nfcast_tjs.hpp"
#include "nfcast_tjs_lex.hpp"
#include "nfcast_tjs_parse.hpp"
#include "nfcast_tjs_compile.hpp"
#include "nfcast_tjs_vm.hpp"
#include <cstdio>
#include <string>

int main() {
  // incontextof
  const char* src = "var tl = %[]; var sl = %[\"x\", 42]; (Dictionary.assign incontextof tl)(sl); var hasX = \"x\" in tl; var xval = tl[\"x\"];";
  nfcast::tjs::run_source(src);
  auto g = nfcast::tjs::last_global_scope;
  auto get = [&](const char* name) { return g ? g->get(name) : nfcast::tjs::Value::nil(); };
  std::printf("hasX = %s (expect true)\n", get("hasX").to_str().c_str());
  std::printf("xval = %s (expect 42)\n", get("xval").to_str().c_str());

  const char* src2 = "var d = %[\"a\", 1, \"b\", 2]; var c = (Dictionary.count incontextof d)();";
  nfcast::tjs::run_source(src2);
  g = nfcast::tjs::last_global_scope;
  std::printf("count via incontextof = %s (expect 2)\n", g->get("c").to_str().c_str());

  // try/catch
  const char* src3 = "var r = \"\"; try { throw \"boom\"; r = \"no\"; } catch (e) { r = e; } finally { r = r + \"!\"; }";
  nfcast::tjs::run_source(src3);
  g = nfcast::tjs::last_global_scope;
  std::printf("try/catch: r = %s (expect \"boom!\")\n", g->get("r").to_str().c_str());

  // Debug.message
  nfcast::tjs::run_source("Debug.message(\"hello\", \"world\");");

  // Basic execution
  const char* src4 = "var x = 1 + 2; if (x > 2) { x = x * 10; } function f(a, b) { return a + b; } var y = f(3, 4); var arr = [10, 20, 30]; var s = 0; for (var i = 0; i < 3; i++) { s = s + arr[i]; }";
  nfcast::tjs::run_source(src4);
  g = nfcast::tjs::last_global_scope;
  std::printf("x = %s (expect 30), y = %s (expect 7), s = %s (expect 60)\n", g->get("x").to_str().c_str(), g->get("y").to_str().c_str(), g->get("s").to_str().c_str());

  std::printf("nfcast-tjs M4+incontextof OK\n");
  return 0;
}
