// The API of nfcast-nix (lib/ast/nix, docs/notes/nfcast-nix.md) without "nfcxx nix" around it. Run by run.sh.
#include <sys/resource.h>
#include <cstdio>
#include <sys/stat.h>
#include <unistd.h>
#include <fstream>
#include <thread>

#include "nfcast_nix_impl.hpp"

using namespace nfcast::nix;

static int bad = 0, checks = 0;
static void is(const Str &what, const Str &got, const Str &want) {
  checks++;
  if (got == want) return;
  bad++;
  printf("FAIL %s\n  got  %s\n  want %s\n", what.c_str(), got.c_str(), want.c_str());
}
struct TestHost : Host {
  Strs lines;
  StrSet settings;
  void log(const Str &l) override { lines.push_back(l); }
  bool on(const char *s) override { return settings.count(s); }
};
// the value of TEXT, all of it evaluated, or "error: ..."
static Str run(const Str &text, const Str &dir = "/") {
  try {
    Value v;
    evalText(text, dir, v);
    forceDeep(v);
    return printValue(v);
  } catch (EvalError &e) {
    return Str("error: ") + e.what();
  } catch (Error &e) {
    return Str("plain error: ") + e.what();
  }
}
static void values() {
  is("arithmetic", run("1 + 2 * 3"), "7");
  is("floats", run("[ (7 / 2) (7 / 2.0) ]"), "[ 3 3.5 ]");
  is("overflow", run("9223372036854775807 + 1"), "error: integer overflow in adding 9223372036854775807 + 1");
  is("strings", run("let a = \"x\"; in \"${a}-${toString 3}\""), "\"x-3\"");
  is("indented strings", run("''\n  a\n    b\n''"), "\"a\\n  b\\n\"");
  is("sets", run("{ b = 1; a.c = 2; } // { b = 3; }"), "{ a = { c = 2; }; b = 3; }");
  is("lists", run("[ 1 ] ++ [ 2 3 ]"), "[ 1 2 3 ]");
  is("paths", run("./a/../b", "/dir"), "/dir/b");
  is("operators", run("[ (1 <= 2) (1 >= 2) (1 != 2) (true -> false) (!false) (true && false || true) ]"), "[ true false true false true true ]");
  is("words that begin as keywords", run("let iff = 1; inn = 2; lett = 3; recs = 4; e = 5; in [ iff inn lett recs e ]"), "[ 1 2 3 4 5 ]");
  is("formals", run("({ a, b ? a + 1, ... }@all: [ a b all.c ]) { a = 1; c = 9; }"), "[ 1 2 9 ]");
  is("missing argument", run("({ a }: a) { }"), "error: function 'anonymous lambda' called without required argument 'a'\n       at «string»:1:2");
  is("functor", run("{ __functor = self: x: self.y + x; y = 2; } 5"), "7");
  is("with", run("with { a = 1; b = 2; }; let a = 10; in a + b"), "12");
  is("inherit", run("let s = { x = 1; y = 2; }; in rec { inherit (s) x y; z = x + y; }"), "{ x = 1; y = 2; z = 3; }");
  is("syntax error", run("1 +"), "error: syntax error, unexpected end of file");
  is("undefined", run("nope"), "error: undefined variable 'nope'");
}
static void lazy() {
  is("an unused argument", run("(x: 1) (throw \"no\")"), "1");
  is("an unused element", run("builtins.length [ (throw \"no\") ]"), "1");
  is("an unused attribute", run("{ a = 1; b = throw \"no\"; }.a"), "1");
  is("an infinite list", run("let ones = [ 1 ones ]; in builtins.head (builtins.elemAt (builtins.elemAt ones 1) 1)"), "1");
  is("a fixed point", run("let fix = f: let x = f x; in x; in (fix (self: { a = 1; b = self.a + 1; })).b"), "2");
  is("a default that needs a later one", run("({ a ? b, b ? 3 }: a) { }"), "3");
  is("infinite recursion", run("let x = x + 1; in x"), "error: infinite recursion encountered");
  is("too deep", run("let f = n: 1 + f (n + 1); in f 0"), "error: stack overflow; max-call-depth exceeded");
  is("tryEval", run("builtins.tryEval (throw \"x\")"), "{ success = false; value = false; }");
  is("map is lazy", run("builtins.length (map (x: throw \"no\") [ 1 2 3 ])"), "3");
  auto &h = static_cast<TestHost &>(interp->host);
  h.lines.clear();
  is("evaluated once", run("let x = builtins.trace \"seen\" 2; in x + x"), "4");
  is("... and told once", joinStr("|", h.lines), "trace: seen");
  // a thunk that failed fails again in the same way, and does not count as running
  Value v;
  evalText("let x = throw \"mine\"; in { a = x; b = x; }", "/", v);
  for (const char *n : {"a", "b", "a"}) {
    Str m;
    try {
      force(*v.at->find(intern(n))->v);
    } catch (EvalError &e) {
      m = e.what();
    }
    is("a failed thunk", m, "mine");
  }
}
// arithmetic on known integers is done when the thunk would be made: what fails still fails only when it is needed
static void ahead() {   // nothing is
  is("an overflow nobody asks for", run("let f = n: x: n; in f 9223372036854775807 (9223372036854775807 + 1)"), "9223372036854775807");
  is("... of a variable", run("(m: (x: m) (m * m)) 9223372036854775807"), "9223372036854775807");
  is("... and one that is asked for", run("(m: (x: x) (m + 1)) 9223372036854775807"), "error: integer overflow in adding 9223372036854775807 + 1");
  is("numbers of both kinds", run("(n: m: map (x: x) [ (n + m) (m - n) (n * n) (n < m) (n == m) (n != m) (n >= m) (n / 0) ]) 2 2.5"), "error: division by zero");
  is("all operators", run("(n: m: map (x: x) [ (n + m) (m - n) (n * m) (n < m) (n <= m) (n > m) (n >= m) (n == m) (n != m) (m / n) ]) 2 6"),
     "[ 8 4 12 true true false false false true 3 ]");
  // commands print these as not evaluated, as stock Nix does
  Value v;
  evalText("(n: [ (n + 1) (n < 2) (n * n) ]) 1", "/", v);
  Str tags;
  for (size_t i = 0; i < v.size(); i++) tags += v.l[i]->tag() == tThunk ? "?" : "!";
  is("elements wait", tags, "???");
  is("a comparison with a string", run("(n: builtins.length [ (n < \"a\") ]) 1"), "1");
}
// a caller's stack, not one of 4 GB: what is too deep for it is an error
static void onThisStack() {
  StackLimit l;
  const int was = interp->maxDepth;
  interp->maxDepth = 1 << 30;
  const Str m = "error: stack overflow (possible infinite recursion)", many(200000, '(');
  is("too deep a call", run("let f = n: 1 + f (n + 1); in f 0"), m);
  is("... a chain of thunks", run("builtins.foldl' (a: b: { v = a.v + b; }) { v = 0; } (builtins.genList (x: x) 300000)"), m);
  is("... an expression", run(many), m);
  // (as many as overflow any stack that is this one's size, whatever a call takes of it: 16 bytes at least)
  rlimit lim{};
  getrlimit(RLIMIT_STACK, &lim);
  const size_t links = lim.rlim_cur == RLIM_INFINITY || lim.rlim_cur > ((size_t)64 << 20) ? 200000 : std::max((size_t)200000, (size_t)lim.rlim_cur / 16);
  Str sum = "1";
  sum.reserve(2 * links + 1);
  for (size_t i = 0; i < links; i++) sum += "*1";
  is("... a chain of operators", run(sum), m);
  is("and all is well after it", run("let f = n: if n == 0 then 0 else 1 + f (n - 1); in f 500"), "500");
  interp->maxDepth = was;
}
// one place in the program that sees sets of several forms
static void sites() {
  is("a select with sets of many forms",
     run("map (s: s.x or 0) [ { x = 1; } { a = 1; x = 2; } { a = 1; b = 2; } { x = 4; z = 1; } { } { a = 1; b = 2; x = 5; } ]"), "[ 1 2 0 4 0 5 ]");
  is("a name that is computed", run("let s = { a = 1; b = 2; }; in map (n: s.${n} or 9) [ \"a\" \"b\" \"c\" \"a\" ]"), "[ 1 2 9 1 ]");
  is("? with sets of many forms", run("map (s: s ? x.y) [ { x.y = 1; } { x = 1; } { a = 1; x.y = 2; } { a = 1; } ]"), "[ true false true false ]");
}
static void hosts(TestHost &h) {
  is("no store", run("\"${/some/file}\""), "error: there is no store that '/some/file' could be copied to");
  is("no derivations", run("derivation { }"), "error: undefined variable 'derivation'");
  is("version comparison", run("map (builtins.compareVersions \"1.10\") [ \"1.9\" \"1.10\" \"1.10pre1\" \"2\" ]"), "[ 1 0 1 -1 ]");
  is("regular expressions", run("builtins.match \"([a-z]+)([0-9]+)\" \"ab12\""), "[ \"ab\" \"12\" ]");
  is("JSON", run("builtins.toJSON (builtins.fromJSON ''{\"b\":[1,2.5,null],\"a\":\"\\u00e9\"}'')"), "\"{\\\"a\\\":\\\"é\\\",\\\"b\\\":[1,2.5,null]}\"");
  is("TOML", run("builtins.fromTOML \"a = 1\\n[t]\\nb = [true]\""), "{ a = 1; t = { b = [ true ]; }; }");
  setenv("NFCAST_NIX_TEST", "there", 1);
  is("the environment", run("builtins.getEnv \"NFCAST_NIX_TEST\""), "\"there\"");
  h.settings = {"pure-eval"};
  is("... not in pure evaluation", run("builtins.getEnv \"NFCAST_NIX_TEST\""), "\"\"");
  is("... nor the home directory", run("~/x"), "error: the path '~/x' can not be resolved in pure mode");
  h.settings.clear();
  h.lines.clear();
  is("a warning", run("builtins.warn \"careful\" 1"), "1");
  is("... goes to the host", joinStr("|", h.lines), "evaluation warning: careful");
}
static void files(const Str &dir) {
  std::ofstream(dir + "/one.nix") << "{ n ? 1 }: { twice = n * 2; file = ./data; }";
  std::ofstream(dir + "/data") << "text";
  mkdir((dir + "/sub").c_str(), 0755);
  std::ofstream(dir + "/sub/default.nix") << "x + 1";
  is("import", run("(import ./one.nix { n = 21; }).twice", dir), "42");
  is("readFile", run("builtins.readFile (import ./one.nix { }).file", dir), "\"text\"");
  is("readDir", run("builtins.readDir ./.", dir), "{ data = \"regular\"; \"one.nix\" = \"regular\"; sub = \"directory\"; }");
  is("scopedImport", run("scopedImport { x = 4; } ./sub", dir), "5");
  is("pathExists", run("map builtins.pathExists [ ./data ./none ]", dir), "[ true false ]");
}
int main(int, char **argv) {
  const Str dir = argv[1];
  auto all = [&] {
    TestHost h;
    State st(h);
    Enter in(st);
    // a builtin of the host, under its own name in the outermost scope and in "builtins"
    AttrsBuilder more;
    addPrimOp(more, "twice", 1, [](Value **a, Pos p, Value &o) { o.mkInt(2 * forceInt(*a[0], p)); });
    addPrimOp(more, "hidden", 1, [](Value **a, Pos p, Value &o) { force(*a[0], p), o = *a[0]; });
    addPrimOp(more, "langVersion", 1, [](Value **, Pos, Value &o) { o.mkNull(); });
    addPrimOp(more, "ten", 10, [](Value **a, Pos p, Value &o) {
      int64_t n = 0;
      for (int i = 0; i < 10; i++) n += forceInt(*a[i], p);
      o.mkInt(n);
    });
    setBuiltins(more, {"twice", "ten"});
    is("a builtin of the host", run("twice 21 + builtins.twice 1 + __hidden 1"), "45");
    is("a builtin with ten parameters", run("map (f: f 10) [ (ten 1 2 3 4 5 6 7 8 9) (__head [ (ten 1 1 1 1 1) ] 1 1 1 1) ]"), "[ 55 19 ]");
    is("... only if it is plain", run("hidden 1"), "error: undefined variable 'hidden'");
    is("... which counts more", run("builtins.langVersion 0"), "null");
    st.maxDepth = 2000;
    onEvalStack([&] { values(), lazy(), ahead(), sites(), hosts(h), files(dir); });
    onThisStack();
    try {
      onEvalStack([] { throw EvalError("from the other stack"); });
    } catch (EvalError &e) {
      is("an error of another stack", e.what(), "from the other stack");
    }
  };
  for (int i = 0; i < 2; i++) all();
  // interpreters do not know of each other, in one thread or in several
  TestHost h1, h2;
  State a(h1), b(h2);
  {
    Enter in(a);
    setBuiltins();
    const Sym s = intern("only-in-a");
    Enter in2(b);
    setBuiltins();
    is("names are the State's", std::to_string(intern("other-in-b") == s), "1");
    is("two at once", run("1 + 1"), "2");
  }
  is("none is entered", std::to_string(interp == nullptr), "1");
  is("a place without one", posStr(5), "");
  std::vector<std::thread> t;
  std::vector<Str> got(4);
  for (int i = 0; i < 4; i++)
    t.emplace_back([&got, i] {
      TestHost h;
      State s(h);
      Enter in(s);
      setBuiltins();
      onEvalStack([&] { got[(size_t)i] = run("builtins.foldl' (a: b: a + b) " + std::to_string(i) + " (builtins.genList (x: x) 1000)"); });
    });
  for (auto &x : t) x.join();
  for (int i = 0; i < 4; i++) is("in a thread", got[(size_t)i], std::to_string(499500 + i));
  printf("%d checks, %d failed\n", checks, bad);
  return bad != 0;
}
