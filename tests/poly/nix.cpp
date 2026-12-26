// nfcpoly nix test: Nix expressions on nfcast-nix (lib/poly/nfcpoly_nix.cpp): values and what stays unevaluated, bound
// functions, objects and variables, Nix functions called from C++, errors both ways, and (with TEST_AST, TEST_JS, ...) other
// languages of the same Context. Exit status 0 when every check passes. Run by tests/poly/run.sh when POLY_LANGS has nix.
#include <algorithm>
#include <cstdio>
#include <functional>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "nfcpoly.hpp"
#include "nfcpoly_nix.hpp"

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
// "CLASS: message" of the script error that F ends with
static std::string error_of(const std::function<void()>& f) {
  try {
    f();
  } catch (const nfcpoly::ScriptError& e) {
    return e.what();
  } catch (const std::exception& e) {
    return std::string("another exception: ") + e.what();
  }
  return "no error";
}

struct Vec3 {
  double x = 0, y = 0, z = 0;
  static int live;
  Vec3() { ++live; }
  Vec3(double a, double b, double c) : x(a), y(b), z(c) { ++live; }
  Vec3(const Vec3& o) : x(o.x), y(o.y), z(o.z) { ++live; }
  ~Vec3() { --live; }
  double len2() const { return x * x + y * y + z * z; }
  Vec3 scaled(double k) const { return Vec3(x * k, y * k, z * k); }
  double mix(double a, double b, double c) const { return x * a + y * b + z * c; }
};
int Vec3::live = 0;

struct Oops : std::runtime_error {
  using std::runtime_error::runtime_error;
};

// what Nix no longer has goes while the context is open
static void collector() {
  Vec3::live = 0;
  static int most;
  most = 0;
  Context ctx;
  ctx.def_class<Vec3>("Vec3").ctor<double, double, double>().field("x", &Vec3::x).method("len2", &Vec3::len2);
  ctx.bind_fn("look", +[](double d) { most = std::max(most, Vec3::live); return d; });
  ctx.set("mine", Vec3(3, 4, 0));
  Value f = ctx.eval_value("nix", "let v = Vec3 1 2 2; big = builtins.genList (x: x) 1000; in k: v.len2 null + k + builtins.length big");
  Value lazy = ctx.eval_value("nix", "[ (Vec3 5 0 0).x (1 + 1) ]");
  nfcast::nix::State& st = nix_state(ctx);
  double sum = 0;
  for (int i = 0; i < 300; i++)
    sum += ctx.eval<double>("nix", "builtins.foldl' (a: k: look (a + (Vec3 k 0 0).x + builtins.length (builtins.genList (x: x) 100))) 0 (builtins.genList (x: x) 200)");
  check(sum == 300 * (19900.0 + 20000), "a long loop");
  check(st.collections > 3, "... was collected");
  check(most < 60000 / 2, "... with its objects, " + std::to_string(most) + " at most");
  // the engine clears nothing of the stack, so a few may stay
  nix_collect(ctx);
  check(Vec3::live < 100, "nix_collect: " + std::to_string(Vec3::live) + " objects are left");
  check(st.liveBytes() < (std::size_t{1} << 20), "... and little memory");
  check(f.execute(1.0).as<double>() == 1010, "a function that is held has its values");
  check(lazy.as<std::vector<double>>() == std::vector<double>({5, 2}), "... and a list what is not evaluated");
  check(ctx.eval<double>("nix", "mine.len2 null") == 25, "... and the context its names");
  Value w = nix_wrap(ctx, nix_value(f));
  f = Value();
  nix_collect(ctx);
  check(w.execute(2.0).as<double>() == 1011, "a value that was wrapped again");
}

static void values(Context& ctx) {
  check(ctx.eval<int>("nix", "1 + 2 * 3") == 7, "an integer");
  check(ctx.eval<double>("nix", "7 / 2.0") == 3.5, "a float");
  check(ctx.eval<bool>("nix", "1 < 2"), "a Boolean");
  check(ctx.eval_value("nix", "null").is_nil(), "null");
  check_eq(ctx.eval<std::string>("nix", "let who = \"C++\"; in \"hello ${who}\""), "hello C++", "a string");
  check_eq(ctx.eval<std::string>("nix", "toString /a/../b"), "/b", "a path");
  std::vector<int> v = ctx.eval<std::vector<int>>("nix", "map (x: x * x) [ 1 2 3 ]");
  check(v == std::vector<int>({1, 4, 9}), "a list");
  auto m = ctx.eval<std::map<std::string, std::vector<int>>>("nix", "{ b = [ 1 ]; a = [ (1 + 1) 3 ]; }");
  check(m.size() == 2 && m["a"] == std::vector<int>({2, 3}) && m["b"].size() == 1, "a set of lists");
  Value s = ctx.eval_value("nix", "{ port = 80; hosts = [ \"a\" \"b\" ]; }");
  check(s.is_map() && !s.is_array(), "a set is a map");
  check(ctx.eval_value("nix", "[ 1 ]").is_array(), "a list is an array");
  check(s.call("port").as<int>() == 80, "an attribute");
  check_eq(s.inspect(), "{ hosts = [ \"a\" \"b\" ]; port = 80; }", "inspect");
  check_eq(s.class_name() + " " + ctx.eval_value("nix", "[ ]").class_name() + " " + ctx.eval_value("nix", "x: x").class_name(), "set list lambda", "types");
  ctx.set("cfg", std::map<std::string, std::vector<int>>{{"ports", {80, 443}}});
  check(ctx.eval<int>("nix", "builtins.elemAt cfg.ports 1 + builtins.length cfg.ports") == 445, "a map and a vector from C++");
  // names stay from one eval to the next
  check(ctx.eval_value("nix", "base = 40; twice = x: x * 2;").is_nil(), "bindings have no value");
  check(ctx.eval<int>("nix", "twice base") == 80, "... and stay");
  ctx.eval<void>("nix", "base = base + 1;");
  check(ctx.eval<int>("nix", "base") == 41, "... until there are new ones, which can use them");
  int sum = 0;
  for (int k = 0; k < 2000; ++k) {
    ctx.set("k", k);
    sum += ctx.eval<int>("nix", "k * 2");
  }
  check(sum == 3998000, "the same code again with another value");
}

static void lazy(Context& ctx) {
  std::vector<std::string> log;
  ctx.bind_fn("note", [&log](std::string s) {
    log.push_back(s);
    return static_cast<long long>(log.size());
  });
  check(ctx.eval<int>("nix", "let a = note \"never\"; b = 5; in b") == 5 && log.empty(), "what is not asked for is not called");
  check(ctx.eval<int>("nix", "let a = note \"once\"; in a + a + a") == 3 && log.size() == 1, "what is asked for is called once");
  Value s = ctx.eval_value("nix", "{ good = note \"good\"; bad = throw \"unread\"; }");
  check(log.size() == 1, "an attribute waits until it is read");
  check(s.call("good").as<int>() == 2 && s.call("good").as<int>() == 2 && log.size() == 2, "... and is evaluated once");
  check_eq(error_of([&] { s.as<std::map<std::string, int>>(); }), "ThrownError: unread", "a conversion reads them all");
  Value inf = ctx.eval_value("nix", "let from = n: { head = n; tail = from (n + 1); }; in from 0");
  check(inf.call("tail").call("tail").call("head").as<int>() == 2, "a list without end");
  check_eq(error_of([&] { inf.as<std::map<std::string, Value>>(); }).substr(0, 53), "another exception: nfcpoly: a value nested too deeply", "... cannot be copied");
}

static void functions(Context& ctx) {
  ctx.bind_fn("scale", [](double v, double k) { return v * k; });
  ctx.bind_fn("answer", [] { return 42; });
  ctx.bind_fn("sum10", [](int a, int b, int c, int d, int e, int f, int g, int h, int i, int j) { return a + b + c + d + e + f + g + h + i + j; });
  ctx.bind_fn("greet", [](std::string who, std::optional<std::string> how) { return how.value_or("hello") + " " + who; }, 1);
  ctx.bind_fn("total", [](std::vector<double> v) {
    double t = 0;
    for (double d : v) t += d;
    return t;
  });
  ctx.bind_fn("apply", [](Value f, int x) { return f.execute(x).as<int>() + 1; });
  check(ctx.eval<double>("nix", "scale 2.5 4") == 10, "a bound function");
  check(ctx.eval<std::vector<double>>("nix", "map (scale 2) [ 1 2 ]") == std::vector<double>({2, 4}), "... with one argument of two");
  check(ctx.eval<int>("nix", "answer null") == 42, "a function without parameters");
  check(ctx.eval<int>("nix", "sum10 1 2 3 4 5 6 7 8 9 10") == 55, "one with ten");
  check_eq(ctx.eval<std::string>("nix", "greet \"nix\" null + \", \" + greet \"you\" \"bye\""), "hello nix, bye you", "null for one that may be missing");
  check(ctx.eval<double>("nix", "total [ 1 (1 + 1) 3.5 ]") == 6.5, "a list as a vector");
  check(ctx.eval<int>("nix", "apply (x: x * 10) 4") == 41, "a Nix function as a parameter");
  // Nix functions in C++
  Value add = ctx.eval_value("nix", "a: b: a + b");
  check(add.execute(3, 4).as<int>() == 7, "a function of Nix called from C++");
  check(add.execute(3).execute(5).as<int>() == 8, "... argument by argument");
  Value conf = ctx.eval_value("nix", "{ name, port ? 80 }: \"${name}:${toString port}\"");
  check_eq(conf.execute(std::map<std::string, std::string>{{"name", "web"}}).as<std::string>(), "web:80", "named parameters from a map");
  Value lib = ctx.eval_value("nix", "{ inc = x: x + 1; pi = 3; __functor = self: x: x + self.pi; }");
  check(lib.call("inc", 4).as<int>() == 5 && lib.call("pi").as<int>() == 3, "functions in a set");
  check(lib.execute(4).as<int>() == 7, "a set that is a function");
}

static void objects(Context& ctx) {
  Vec3 pos(1, 2, 3);
  int counter = 5;
  ctx.def_class<Vec3>("Vec3").ctor<double, double, double>().field("x", &Vec3::x).field("y", &Vec3::y).field("z", &Vec3::z)
      .method("len2", &Vec3::len2).method("scaled", &Vec3::scaled).method("mix", &Vec3::mix);
  ctx.bind("pos", pos);
  ctx.bind("counter", counter);
  ctx.bind_fn("tick", [&counter] { return ++counter; });
  ctx.bind_fn("ylen", [](const Vec3& v) { return v.y; });
  check(ctx.eval<double>("nix", "pos.x + pos.len2 null") == 15, "a property and a method");
  pos.x = 10;
  check(ctx.eval<double>("nix", "pos.x") == 10, "a bound object is this very object");
  ctx.set("both", std::vector<Vec3>{Vec3(1, 1, 1), Vec3(2, 2, 2)});
  check(ctx.eval<double>("nix", "builtins.foldl' (a: v: a + v.x) 0 both") == 3, "a vector of objects from C++");
  check(ctx.eval<int>("nix", "counter") == 5 && ++counter && ctx.eval<int>("nix", "counter") == 6, "a bound variable is read by each eval");
  check(ctx.eval<int>("nix", "let c = counter; in builtins.seq c (builtins.seq (tick null) (c + counter))") == 12, "... once: it is one value all through");
  check(ctx.eval<double>("nix", "(Vec3 3 4 0).len2 null") == 25, "a constructor");
  check(ctx.eval<std::vector<double>>("nix", "map (v: v.x) [ (Vec3 1 2 3) ((Vec3 1 2 3).scaled 4) pos ]") == std::vector<double>({1, 4, 10}), "objects in a list");
  check(ctx.eval<double>("nix", "let v = Vec3 1 2 3; in v.mix 1 10 100") == 321, "a method with parameters");
  check(ctx.eval<double>("nix", "ylen (pos.scaled 2)") == 4, "an object as an argument");
  Value v = ctx.eval_value("nix", "Vec3 7 8 9");
  check(v.as<Vec3&>().z == 9 && v.class_name() == "Vec3", "an object comes back to C++ as itself");
  check(v.call("len2").as<double>() == 194 && v.call("x").as<double>() == 7, "... and has its methods");
  check_eq(ctx.eval<std::string>("nix", "builtins.concatStringsSep \" \" (builtins.attrNames pos)"), "len2 mix scaled x y z", "it is a set");
  check_eq(error_of([&] { ctx.eval<double>("nix", "ylen (pos // { y = 1; })"); }).substr(0, 9), "TypeError", "one that // made is a plain set");
}

static void errors(Context& ctx) {
  ctx.bind_fn("oops", [](std::string m) -> int { throw Oops(m); });
  ctx.bind_fn("through", [](Value f) { return f.execute(1); });
  check_eq(error_of([&] { ctx.eval<int>("nix", "1 + \"a\""); }).substr(0, 10), "EvalError:", "an error of evaluation");
  check_eq(error_of([&] { ctx.eval<int>("nix", "throw \"mine\""); }), "ThrownError: mine", "throw");
  check_eq(error_of([&] { ctx.eval<int>("nix", "assert 1 == 2; 3"); }), "ThrownError: assertion '1 == 2' failed", "assert");
  check_eq(error_of([&] { ctx.eval<int>("nix", "nope"); }), "EvalError: undefined variable 'nope'", "an undefined name");
  check_eq(error_of([&] { ctx.eval<int>("nix", "a = nope;"); }), "EvalError: undefined variable 'nope'", "... in a binding");
  check_eq(error_of([&] { ctx.eval<int>("nix", "scale 1 \"x\""); }).substr(0, 10), "TypeError:", "a wrong argument");
  check_eq(error_of([&] { ctx.eval_value("nix", "{ a = 1; }").call("b"); }).substr(0, 40), "NoMethodError: no attribute 'b' in a set", "a missing attribute");
  check_eq(error_of([&] { ctx.eval<int>("nix", "let x = x; in x"); }), "EvalError: infinite recursion encountered", "infinite recursion");
  check_eq(error_of([&] { ctx.eval<int>("nix", "let f = n: 1 + f (n + 1); in f 0"); }).substr(0, 25), "EvalError: stack overflow", "recursion without end");
  try {
    ctx.eval<int>("nix", "1 +");
    check(false, "a syntax error");
  } catch (const nfcpoly::SyntaxError& e) {
    check_eq(e.what(), "SyntaxError: syntax error, unexpected end of file", "a syntax error");
  }
  try {
    ctx.eval<int>("nix", "let\n  f = x: x + null;\nin f 1");
    check(false, "a place");
  } catch (const nfcpoly::ScriptError& e) {
    check(e.backtrace().size() >= 2 && e.backtrace()[0].find(":2:") != std::string::npos, "the place and the calls are the backtrace");
  }
  // C++ exceptions go through Nix as they are
  try {
    ctx.eval<int>("nix", "let v = [ (oops \"from C++\") ]; in (builtins.tryEval (builtins.head v)).value");
    check(false, "a host exception comes back");
  } catch (const Oops& e) {
    check_eq(e.what(), "from C++", "a host exception comes back");
  }
  check(ctx.eval<bool>("nix", "(builtins.tryEval (through (x: throw \"inner\"))).success == false"), "a throw that went through C++ is still one");
  check_eq(error_of([&] { ctx.eval<int>("nix", "through (x: x + \"a\")"); }).substr(0, 10), "EvalError:", "... and so is another error");
  check(ctx.eval<int>("nix", "1 + 1") == 2, "all is well after them");
  // deeper than this thread's stack: on one of the engine's own
  int deep = 0;
  {
    nfcpoly::Value f = ctx.eval_value("nix", "let f = n: if n == 0 then 0 else 1 + f (n - 1); in f");
    nfcast::nix::State& st = nfcpoly::nix_state(ctx);
    st.maxDepth = 1000000;
    nfcast::nix::Enter in(st);
    nfcast::nix::onEvalStack([&] { deep = f.execute(300000).as<int>(); });
    st.maxDepth = 10000;
  }
  check(deep == 300000, "300000 calls deep on a stack of its own");
}

static void engine(Context& ctx) {
  nfcast::nix::State& st = nfcpoly::nix_state(ctx);
  Value f = ctx.eval_value("nix", "x: x + 1");
  nfcast::nix::Value& raw = nfcpoly::nix_value(f);
  check(raw.isFn(), "the engine's value");
  nfcast::nix::Enter in(st);
  auto* arg = nfcast::nix::newValue();
  arg->mkInt(4);
  auto* app = nfcast::nix::newValue();
  app->mkApp(&raw, arg);
  check(nfcpoly::nix_wrap(ctx, *app).as<int>() == 5, "a Value for one that the engine made");
}

static void others(Context& ctx) {
  ctx.enable_json();
  check(ctx.eval<bool>("nix", "(json.decode \"{\\\"a\\\": [1, 2]}\").a == [ 1 2 ] && json.encode { b = [ 1 (1 + 1) ]; } == \"{\\\"b\\\":[1,2]}\""), "the json module");
  Value s = ctx.eval_value("nix", "{ n = 3; xs = map (x: x * 2) [ 1 2 3 ]; }");
#ifdef TEST_AST
  check(ctx.eval_value("ast", "function(t) return t.n + #t.xs + t.xs[3] end").execute(s).as<int>() == 12, "a Nix set in Lua (nfcast)");
  Value t = ctx.eval_value("ast", "{ 1, 2, 'x' }");
  check_eq(ctx.eval_value("nix", "l: toString l").execute(t).as<std::string>(), "1 2 x", "a Lua table in Nix");
  check_eq(ctx.eval_value("ast", "function(f) return pcall(f) end").class_name(), "function", "Lua beside it");
#endif
#ifdef TEST_JS
  check(ctx.eval_value("js", "(s) => s.n + s.xs.reduce((a, b) => a + b, 0)").execute(s).as<int>() == 15, "a Nix set in JavaScript");
  check(ctx.eval_value("nix", "o: o.a.b").execute(ctx.eval_value("js", "({a: {b: 9}})")).as<int>() == 9, "a JavaScript object in Nix");
#endif
#ifdef TEST_PYTHON
  check(ctx.eval_value("python", "lambda s: s['n'] + sum(s['xs'])").execute(s).as<int>() == 15, "a Nix set in Python");
  check(ctx.eval_value("nix", "d: d.k").execute(ctx.eval_value("python", "{'k': 7}")).as<int>() == 7, "a Python dict in Nix");
#endif
#ifdef TEST_RUBY
  check(ctx.eval_value("ruby", "proc { |s| s['n'] + s['xs'].sum }").execute(s).as<int>() == 15, "a Nix set in Ruby");
  check(ctx.eval_value("nix", "h: h.k").execute(ctx.eval_value("ruby", "{'k' => 7}")).as<int>() == 7, "a Ruby hash in Nix");
#endif
  // a C++ function that calls into another language, from Nix
  ctx.bind_fn("run", [&ctx](std::string lang, std::string code) { return ctx.eval_value(lang, code); });
#ifdef TEST_AST
  check(ctx.eval<int>("nix", "run \"ast\" \"6 * 7\" + 1") == 43, "Nix that evaluates Lua");
#endif
  check(ctx.eval<int>("nix", "run \"nix\" \"1 + 1\" + 1") == 3, "Nix that evaluates Nix");
}

int main() {
  Value kept;
  {
    Context ctx;
    values(ctx);
    lazy(ctx);
    functions(ctx);
    objects(ctx);
    errors(ctx);
    engine(ctx);
    others(ctx);
    Context two;  // contexts do not know of each other
    check(two.eval<int>("nix", "let a = 2; in a") == 2, "a second context");
    check_eq(error_of([&] { two.eval<int>("nix", "twice 1"); }), "EvalError: undefined variable 'twice'", "... with names of its own");
  }
  Vec3::live = 0;  // the Ruby backend keeps what was bound (poly.md, "Limitations")
  {
    Context ctx;
    ctx.def_class<Vec3>("Vec3").ctor<double, double, double>().field("x", &Vec3::x).method("scaled", &Vec3::scaled);
    ctx.set("both", std::vector<Vec3>{Vec3(1, 1, 1), Vec3(2, 2, 2)});
    check(ctx.eval<double>("nix", "(builtins.head both).x + ((Vec3 1 2 3).scaled 2).x") == 3 && Vec3::live > 0, "objects that Nix holds");
    kept = ctx.eval_value("nix", "x: x");
  }
  check(Vec3::live == 0, "the objects went with the context");
  collector();
  check(error_of([&] { kept.execute(1); }) != "no error", "a function outlives its context, but cannot be called");
  std::printf("%d checks, %d failed\n", checks, failures);
  return failures ? 1 : 0;
}
