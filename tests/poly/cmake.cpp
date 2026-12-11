// nfcpoly cmake test: CMake scripts on nfcast-cmake (lib/poly/nfcpoly_cmake.cpp) with bound functions, objects and
// variables, sequential code whose processes run at the same time (the dependency graph), errors both ways, and (with TEST_AST) other languages of the same Context. Exit status 0 when
// every check passes. Run by tests/poly/run.sh when POLY_LANGS has cmake (or by hand: see docs/notes/poly.md, "CMake").
#include <chrono>
#include <cstdio>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

#include "nfcpoly.hpp"
#include "nfcpoly_cmake.hpp"

using nfcpoly::Context;
using nfcpoly::Value;

static int failures = 0, checks = 0;
static void check(bool ok, const std::string& what) {
  ++checks;
  if (!ok) {
    ++failures;
    std::printf("FAIL %s\n", what.c_str());
  }
}
static void check_eq(const std::string& got, const std::string& want, const std::string& what) {
  ++checks;
  if (got != want) {
    ++failures;
    std::printf("FAIL %s\n  got:  [%s]\n  want: [%s]\n", what.c_str(), got.c_str(), want.c_str());
  }
}

struct Vec3 {
  double x = 0, y = 0, z = 0;
  Vec3() {}
  Vec3(double a, double b, double c) : x(a), y(b), z(c) {}
  double len2() const { return x * x + y * y + z * z; }
  Vec3 scaled(double k) const { return Vec3(x * k, y * k, z * k); }
};

struct Oops : std::runtime_error {
  using std::runtime_error::runtime_error;
};

int main() {
  Context ctx;
  int counter = 5;
  std::vector<std::string> log;
  ctx.def_class<Vec3>("Vec3").ctor<double, double, double>().field("x", &Vec3::x).field("y", &Vec3::y).field("z", &Vec3::z)
      .method("len2", &Vec3::len2).method("scaled", &Vec3::scaled);
  ctx.bind_fn("scale", [](double v, double k) { return v * k; });
  ctx.bind_fn("note", [&log](std::string s) { log.push_back(s); });
  ctx.bind_fn("words", [](std::vector<std::string> w) { return static_cast<long long>(w.size()); });
  ctx.bind_fn("flag", [](bool b) { return b ? std::string("yes") : std::string("no"); });
  ctx.bind_fn("range", [](int n) {
    std::vector<int> v;
    for (int k = 0; k < n; ++k) v.push_back(k);
    return v;
  });
  ctx.bind_fn("oops", [](std::string m) -> int { throw Oops(m); });
  ctx.bind("counter", counter);
  Vec3 origin(1, 2, 3);
  ctx.bind("origin", origin);
  ctx.set("greeting", std::string("hi; there"));

  // values: strings, lists, return(PROPAGATE)
  check_eq(ctx.eval<std::string>("cmake", "${greeting}"), "hi; there", "a bound value");
  check_eq(ctx.eval<std::string>("cmake", "set(A 1 2 3)\nreturn(PROPAGATE A)"), "1;2;3", "a list comes as its text");
  Value m = ctx.eval_value("cmake", "set(P x)\nset(Q y)\nreturn(PROPAGATE P Q)");
  check(m.is_map(), "two propagated variables are a map");
  auto mm = m.as<std::map<std::string, std::string>>();
  check(mm["P"] == "x" && mm["Q"] == "y", "the map's values");
  check(ctx.eval_value("cmake", "set(N 1)").is_nil(), "no PROPAGATE: nil");
  check_eq(ctx.eval<std::string>("cmake", "\"${A}-${N}\""), "1;2;3-1", "an argument list is evaluated");

  // bound functions: the result variable first
  check_eq(ctx.eval<std::string>("cmake", "scale(r 2.5 4)\nreturn(PROPAGATE r)"), "10.0", "a double result");
  ctx.eval<void>("cmake", "note(\"from cmake\")");
  check(log.size() == 1 && log[0] == "from cmake", "a void function takes no result variable");
  check_eq(ctx.eval<std::string>("cmake", "words(n a b c d)\nreturn(PROPAGATE n)"), "4", "a vector parameter from a list");
  check_eq(ctx.eval<std::string>("cmake", "flag(a ON)\nflag(b off)\nset(r \"${a},${b}\")\nreturn(PROPAGATE r)"), "yes,no", "bools");
  check_eq(ctx.eval<std::string>("cmake", "range(r 4)\nlist(LENGTH r n)\nreturn(PROPAGATE r)"), "0;1;2;3", "a vector result is a list");
  // a bound variable reads and writes through
  check_eq(ctx.eval<std::string>("cmake", "${counter}"), "5", "live read");
  ctx.eval<void>("cmake", "math(EXPR c \"${counter} * 3\")\nset(counter ${c})");
  check(counter == 15, "live write");

  // objects
  std::string script = R"(
Vec3(v 3 4 0)
nfcpoly(CALL l ${v} len2)
nfcpoly(GET x ${v} x)
nfcpoly(SET ${v} z 12)
nfcpoly(CALL l2 ${v} len2)
nfcpoly(CALL w ${v} scaled 2)
nfcpoly(GET wx ${w} x)
nfcpoly(CLASS cls ${w})
nfcpoly(GET ox ${origin} x)
nfcpoly(SET ${origin} y 20)
set(r "${l} ${x} ${l2} ${wx} ${cls} ${ox}")
return(PROPAGATE r v)
)";
  Value obj = ctx.eval_value("cmake", script);
  auto om = obj.as<std::map<std::string, Value>>();
  check_eq(om["r"].as<std::string>(), "25.0 3.0 169.0 6.0 Vec3 1.0", "methods, properties, a returned object");
  check(origin.y == 20, "a bound object is shared");
  check(om["v"].class_name() == "Vec3" && om["v"].as<Vec3&>().z == 12, "an object comes back to C++ as itself");
  check_eq(om["v"].call("len2").as<std::string>() == "169.0" ? "ok" : "no", "ok", "a method called from C++");

  // a CMake function called from C++: its result is what it sends to the caller
  ctx.eval<void>("cmake", "function(join_with sep out)\n  string(JOIN \"${sep}\" j ${ARGN})\n  set(${out} \"${j}\" PARENT_SCOPE)\nendfunction()");
  check_eq(ctx.eval_value("cmake", "join_with").execute("+", "OUT", "a", "b", 3).as<std::string>(), "a+b+3", "execute a command");

  // plain sequential CMake: the dependency graph starts both processes before either ends, and a bound function (a host
  // command, which the graph cannot see into) waits until what came before it is done
  auto t0 = std::chrono::steady_clock::now();
  std::string tasks = R"(
function(work tag out)
  execute_process(COMMAND sh -c "sleep 0.3; echo ${tag}" OUTPUT_VARIABLE o OUTPUT_STRIP_TRAILING_WHITESPACE)
  set(${out} "${o}" PARENT_SCOPE)
endfunction()
work(one R1)
work(two R2)
note("main ${R1} ${R2}")
scale(s 2 21)
set(r "${R1}:${s} ${R2}:${s}")
return(PROPAGATE r)
)";
  check_eq(ctx.eval<std::string>("cmake", tasks), "one:42.0 two:42.0", "results of the processes");
  double el = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  check(el < 0.55, "the two processes ran at the same time");
  check(log.size() == 2 && log[1] == "main one two", "a host command saw both results");

  // errors
  try {
    ctx.eval<void>("cmake", "message(FATAL_ERROR \"boom\")");
    check(false, "FATAL_ERROR raises");
  } catch (const nfcpoly::ScriptError& e) {
    check(e.class_name() == "CMakeError" && e.message().find("boom") != std::string::npos, "ScriptError CMakeError");
  }
  try {
    ctx.eval<void>("cmake", "if(\n");
    check(false, "a syntax error raises");
  } catch (const nfcpoly::SyntaxError&) {
    check(true, "SyntaxError");
  }
  try {
    ctx.eval<void>("cmake", "oops(r \"from C++\")");
    check(false, "a host exception comes back");
  } catch (const Oops& e) {
    check(std::string(e.what()) == "from C++", "the very C++ exception, unrescued");
  }
  try {
    ctx.eval<void>("cmake", "execute_process(COMMAND true RESULT_VARIABLE rc)\nif(rc EQUAL 0)\n  oops(r deep)\nendif()");
    check(false, "a host exception after a deferred process");
  } catch (const Oops& e) {
    check(std::string(e.what()) == "deep", "the C++ exception from a block that waited for a process");
  }
  try {
    ctx.eval<void>("cmake", "async(h f)");
    check(false, "async is gone");
  } catch (const nfcpoly::ScriptError& e) {
    check(e.message().find("Unknown CMake command") != std::string::npos, "async is an unknown command");
  }
  try {
    ctx.eval<void>("cmake", "scale(r notanumber 2)");
    check(false, "a bad argument raises");
  } catch (const nfcpoly::ScriptError& e) {
    check(e.message().find("expected a number") != std::string::npos, "TypeError for a bad number");
  }
  try {
    ctx.eval<void>("cmake", "scale(r 1)");
    check(false, "a wrong argument count raises");
  } catch (const nfcpoly::ScriptError& e) {
    check(e.message().find("wrong number of arguments") != std::string::npos, "ArgumentError");
  }

  // the State behind the context
  nfcast::cmake::State& S = nfcpoly::cmake_state(ctx);
  ctx.eval<void>("cmake", "add_library(core STATIC a.c)\nset_property(TARGET core PROPERTY TAG from-cmake)");
  check(S.targets().size() == 1 && S.targets()[0] == "core", "targets");
  check_eq(S.get_property(nfcast::cmake::PropScope::Target, "core", "TAG").value_or("?"), "from-cmake", "properties");

#ifdef TEST_AST
  // other languages of the same context
  check_eq(ctx.eval<std::string>("cmake", "nfcpoly(EVAL r ast \"return 6 * 7\")\nreturn(PROPAGATE r)"), "42", "cmake -> ast");
  Value table = ctx.eval_value("ast", "return {1, 2, 'x'}");
  check_eq(ctx.eval_value("cmake", "join_with").execute("-", "o", table).as<std::string>(), "1-2-x", "an ast table is a CMake list");
  check(ctx.eval<double>("ast", "return origin.y") == 20, "ast sees what cmake set in the shared object");
#endif

  std::printf("%d/%d cmake checks passed\n", checks - failures, checks);
  return failures ? 1 : 0;
}
