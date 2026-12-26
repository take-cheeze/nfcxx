// nfceval host test: exit status 0 when every check passes. Run by tests/eval/run.sh, which sets
// NFCEVAL_CACHE, NFCXX, NFCXX_BACKEND and passes the include directory of vec3.hpp as argv[1].
#include <pthread.h>

#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>

// The library is a separate translation unit (lib/eval/nfceval.cpp, linked by tests/eval/run.sh), or, in
// tests/eval/host_single.cpp, is #included ahead of this file to build everything as one translation unit.
#include "nfceval.hpp"
#include "vec3.hpp"

double Vec3::len2() const { return x * x + y * y + z * z; }
void Vec3::scale(double k) { x *= k; y *= k; z *= k; }
int Counter::bump(int by) { n += by; return n; }

static int failures = 0;
#define CHECK(c)                                                          \
  do {                                                                    \
    if (!(c)) {                                                           \
      std::printf("FAIL line %d: %s\n", __LINE__, #c);                    \
      ++failures;                                                         \
    }                                                                     \
  } while (0)

static double scale_fn(double v) { return v * 10.0; }
static int calls = 0;
static int bump_global(int a, int b) { ++calls; return a + b; }
static void say(const std::string& s) { std::printf("say: %s\n", s.c_str()); }

// The adaptive mode's test: a function of a snippet, called by two threads at once.
typedef long (*WorkFn)(long);
static WorkFn work_fn;
static void* work_thread(void* arg) {
  long bad = 0;
  for (long k = 0; k < 400; ++k) bad += work_fn(50 + k % 2) != (k % 2 ? 51 * 50 / 2 + 51 : 50 * 49 / 2 + 50);
  *static_cast<long*>(arg) = bad;
  return nullptr;
}
static long thrower(long x) {
  if (x < 0) throw std::runtime_error("host: negative");
  return x;
}

static int run_tests(int argc, char** argv);
int main(int argc, char** argv) {
  try {
    return run_tests(argc, argv);
  } catch (const std::exception& e) {
    std::printf("uncaught exception: %s\n", e.what());
    return 2;
  }
}

static int run_tests(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  std::string inc = argc > 1 ? argv[1] : ".";
  nfceval::Engine eng;
  std::printf("-- route: %s\n", eng.route() == nfceval::Engine::Route::jit ? "jit (in process)" : "shared object");
  eng.add_flag("-I" + inc);
  eng.include("<vector>");
  eng.include("<stdexcept>");
  eng.include("vec3.hpp");

  int counter = 0;
  Vec3 pos{1, 2, 3};
  eng.bind("counter", counter);
  eng.bind("pos", pos);

  std::printf("-- scalar and struct bindings by reference; statements and `return`\n");
  CHECK(eng.eval<int>("counter += 2; return counter * 3;") == 6);
  CHECK(counter == 2);
  CHECK(eng.eval<double>("return pos.x + pos.y + pos.z;") == 6.0);
  eng.eval_void("pos.x = 42; counter = 7;");
  CHECK(pos.x == 42 && counter == 7);

  std::printf("-- bare expression, and stmts; expr\n");
  CHECK(eng.eval<int>("counter * 2") == 14);
  CHECK(eng.eval<int>("counter = 5; counter + 1") == 6 && counter == 5);
  CHECK(eng.eval<int>("int s = 0; for (int i = 0; i < 4; ++i) { s += i; } return s;") == 6);

  std::printf("-- result types\n");
  CHECK(eng.eval<bool>("counter == 5") == true);
  CHECK(eng.eval<bool>("counter == 6") == false);
  CHECK(eng.eval<double>("1.5 * 2") == 3.0);
  CHECK(eng.eval<std::string>("std::string(\"count=\") + std::to_string(counter)") == "count=5");
  CHECK(eng.eval<long>("(long)counter * 1000000000L") == 5000000000L);

  std::printf("-- const binding: reads work, writes are rejected at compile time\n");
  const int limit = 99;
  eng.bind("limit", limit);
  CHECK(eng.eval<int>("limit + 1") == 100);
  bool cerr_caught = false;
  try {
    eng.eval_void("limit = 1;");
  } catch (const nfceval::CompileError& e) {
    cerr_caught = std::string(e.what()).find("snippet") != std::string::npos;
  }
  CHECK(cerr_caught);

  std::printf("-- function bindings: function pointer, plain function, capturing lambda, void/string args\n");
  eng.bind_fn("scale", &scale_fn);
  eng.bind_fn("add", bump_global);
  int captured = 100;
  eng.bind_fn("addc", [&captured](int a) { captured += a; return captured; });
  eng.bind_fn("say", say);
  CHECK(eng.eval<double>("scale(pos.y)") == 20.0);
  CHECK(eng.eval<int>("add(counter, 1)") == 6 && calls == 1);
  CHECK(eng.eval<int>("addc(5) + addc(6)") == 105 + 111 && captured == 111);
  eng.eval_void("say(\"hello from the snippet\")");

  std::printf("-- methods on bound objects: inline, out of line (exported by the host), and bind_method\n");
  CHECK(eng.eval<double>("pos.dot(pos)") == 42.0 * 42 + 4 + 9);
  CHECK(eng.eval<double>("pos.len2()") == 42.0 * 42 + 4 + 9);
  eng.eval_void("pos.scale(0.5);");
  CHECK(pos.x == 21 && pos.y == 1);
  Counter cn;
  eng.bind("cn", cn);
  CHECK(eng.eval<int>("cn.bump(3); return cn.bump(4);") == 7 && cn.n == 7);
  eng.bind_method("Vec3_len2", &Vec3::len2);
  eng.bind_method("Vec3_scale", &Vec3::scale);
  eng.bind_method("Counter_bump", &Counter::bump);
  CHECK(eng.eval<double>("Vec3_scale(pos, 2); return Vec3_len2(pos);") == 42.0 * 42 + 4 + 9);
  CHECK(eng.eval<int>("Counter_bump(cn, 1)") == 8);

  std::printf("-- headers' types work through the prelude too\n");
  CHECK(eng.eval<int>("std::vector<int> v{1, 2, 3}; v.push_back(4); return (int)v.size();") == 4);

  std::printf("-- multiple evals reuse the cache: same snippet and bindings, no new compile or load\n");
  unsigned c0 = eng.compiles(), l0 = eng.loads();
  for (int i = 0; i < 5; ++i) {
    counter = i;
    CHECK(eng.eval<int>("counter * 2") == 2 * i);
  }
  CHECK(eng.compiles() - c0 <= 1 && eng.loads() - l0 <= 1);
  c0 = eng.compiles(); l0 = eng.loads();
  CHECK(eng.eval<int>("counter * 2") == 8);
  CHECK(eng.compiles() == c0 && eng.loads() == l0);
  {
    // a second engine with the same cache directory loads the shared object without compiling
    nfceval::Engine eng2;
    eng2.add_flag("-I" + inc);
    eng2.include("<vector>");
    eng2.include("<stdexcept>");
    eng2.include("vec3.hpp");
    int counter2 = 21;
    eng2.bind("counter", counter2);
    eng2.bind("pos", pos);
    eng2.bind("limit", limit);
    eng2.bind_fn("scale", &scale_fn);
    eng2.bind_fn("add", bump_global);
    eng2.bind_fn("addc", [&captured](int a) { return a; });
    eng2.bind_fn("say", say);
    eng2.bind("cn", cn);
    eng2.bind_method("Vec3_len2", &Vec3::len2);
    eng2.bind_method("Vec3_scale", &Vec3::scale);
    eng2.bind_method("Counter_bump", &Counter::bump);
    CHECK(eng2.eval<int>("counter * 2") == 42);
    CHECK(eng2.compiles() == 0 && eng2.loads() == 1);
    // jit: the machine code too comes from the cache (the first engine saved it), nothing is compiled
    if (eng2.route() == nfceval::Engine::Route::jit) {
      CHECK(eng2.jit_cached() > 0 && eng2.jit_compiled() == 0);
      if (eng2.jit_compiled() != 0) std::printf("jit: %lu cached, %lu compiled\n", eng2.jit_cached(), eng2.jit_compiled());
    }
  }

  std::printf("-- compile error: exception with the compiler's output, snippet line numbers\n");
  bool got = false;
  try {
    eng.eval<int>("int a = 1;\nint b = ;\nreturn a + b;");
  } catch (const nfceval::CompileError& e) {
    std::string w = e.what();
    got = w.find("snippet") != std::string::npos && w.find("line 2") != std::string::npos;
    if (!got) std::printf("compile error text:\n%s\n", w.c_str());
  }
  CHECK(got);
  got = false;
  try {
    eng.eval<int>("return undefined_name;");
  } catch (const nfceval::Error& e) {
    got = std::string(e.what()).find("undefined_name") != std::string::npos;
  }
  CHECK(got);

  std::printf("-- exception thrown by the snippet comes back as RuntimeError; the engine still works afterwards\n");
  got = false;
  try {
    eng.eval<int>("if (counter >= 0) throw std::runtime_error(\"boom from snippet\"); return 1;");
  } catch (const nfceval::RuntimeError& e) {
    got = std::string(e.what()) == "boom from snippet";
  }
  CHECK(got);
  got = false;
  try {
    eng.eval_void("throw 42;");
  } catch (const nfceval::RuntimeError& e) {
    got = std::string(e.what()) == "unknown exception";
  }
  CHECK(got);
  got = false;
  try {
    eng.eval<int>("counter = 1;");  // statements only: no value
  } catch (const nfceval::RuntimeError& e) {
    got = std::string(e.what()).find("did not return") != std::string::npos;
  }
  CHECK(got);
  CHECK(eng.eval<int>("counter + 1") == 2 && counter == 1);

  // libstdc++ throws inside the snippet (std::__throw_out_of_range_fmt): the EH shim of the host (docs/notes/eh-shim.md)
  // makes it an EDG exception, which the snippet's own handler catches, or the entry function turns into a RuntimeError
  std::printf("-- exception thrown by libstdc++ inside the snippet\n");
  CHECK(eng.eval<int>("std::vector<int> v(3); try { (void)v.at(9); } catch (const std::out_of_range&) { return 1; } return 0;") == 1);
  got = false;
  try {
    eng.eval<int>("std::vector<int> v(3); (void)v.at(9); return 0;");
  } catch (const nfceval::RuntimeError& e) {
    // (libstdc++'s message, or libc++'s: "vector")
    got = std::string(e.what()).find("vector::_M_range_check") != std::string::npos || std::string(e.what()) == "vector";
  }
  CHECK(got);

  // A bound host function throws through the snippet's frames: Path B's code (a shared object, or the JIT's in process, with its
  // unwind tables registered) unwinds with the host's own runtime. The gcc backend's snippets use EDG's runtime (docs/notes/eval.md).
  const char* be = std::getenv("NFCXX_BACKEND");
  if (!(be && std::string(be) == "gcc")) {
    std::printf("-- exception thrown by a bound host function, caught in the snippet or passed on as RuntimeError\n");
    eng.bind_fn("host_throw", [](int v) -> int {
      if (v > 0) throw std::runtime_error("thrown by the host");
      return v;
    });
    CHECK(eng.eval<int>("struct D { int& c; ~D() { ++c; } }; int n = 0; try { D d{n}; return host_throw(1); }"
                        " catch (const std::runtime_error& e) { return std::string(e.what()) == \"thrown by the host\" ? 10 + n : 0; }") == 11);
    got = false;
    try {
      eng.eval<int>("host_throw(2)");
    } catch (const nfceval::RuntimeError& e) {
      got = std::string(e.what()) == "thrown by the host";
    }
    CHECK(got);
    eng.unbind("host_throw");
  }

  std::printf("-- rebinding: same name, new object (same type: no recompile), then a different type\n");
  int other = 1000;
  eng.bind("counter", other);
  c0 = eng.compiles();
  CHECK(eng.eval<int>("counter * 2") == 2000);
  CHECK(eng.compiles() == c0);
  eng.eval_void("counter = 1;");
  CHECK(other == 1);
  double dval = 2.5;
  eng.bind("counter", dval);
  CHECK(eng.eval<double>("counter * 2") == 5.0);
  eng.eval_void("counter = 9.5;");
  CHECK(dval == 9.5);
  eng.unbind("counter");
  got = false;
  try {
    eng.eval<int>("counter");
  } catch (const nfceval::CompileError&) {
    got = true;
  }
  CHECK(got);

  std::printf("-- unspellable type: a clear error rather than a broken compile\n");
  auto lam = [] { return 1; };
  got = false;
  try {
    eng.bind("lam", lam);
  } catch (const nfceval::Error&) {
    got = true;
  }
  CHECK(got);

  std::printf("-- a missing driver is an Error, not a CompileError\n");
  {
    nfceval::Engine bad;
    bad.set_driver("/nonexistent/nfcxx");
    got = false;
    try {
      bad.eval<int>("1");
    } catch (const nfceval::CompileError&) {
    } catch (const nfceval::Error&) {
      got = true;
    }
    CHECK(got);
  }

  std::printf("-- prelude: globals with constructors and destructors in the snippet's translation unit\n");
  {
    nfceval::Engine e3;
    e3.add_flag("-I" + inc);
    e3.prelude("struct G { int v; G() : v(11) {} ~G() {} }; static G g_global; static int helper(int x) { return x + g_global.v; }");
    CHECK(e3.eval<int>("helper(1)") == 12);
  }

  std::printf("-- forget: the snippet's static destructors run now, and a later eval loads it again\n");
  {
    nfceval::Engine e4;
    int dtors = 0;
    e4.bind("dtors", dtors);
    const char* snip = "struct D { int* p; ~D() { ++*p; } }; static D d{&dtors}; return 5;";
    CHECK(e4.eval<int>(snip) == 5);
    CHECK(dtors == 0);
    unsigned n = e4.loads();
    CHECK(e4.forget<int>(snip));
    CHECK(dtors == 1);
    CHECK(!e4.forget<int>(snip));  // not loaded any more
    CHECK(e4.eval<int>(snip) == 5);
    CHECK(e4.loads() == n + 1);
    CHECK(e4.forget<int>(snip));
    CHECK(dtors == 2);
    CHECK(e4.loaded() == 0 && e4.forgotten() == 2);

    std::printf("-- set_max_loaded: the least recently used snippets beyond the limit are forgotten\n");
    e4.set_max_loaded(2);
    CHECK(e4.eval<int>("return 1;") == 1);
    CHECK(e4.eval<int>("return 2;") == 2);
    CHECK(e4.eval<int>("return 1;") == 1);
    CHECK(e4.eval<int>("return 3;") == 3);  // "return 2;" goes
    CHECK(e4.loaded() == 2 && e4.forgotten() == 3);
    n = e4.loads();
    CHECK(e4.eval<int>("return 1;") == 1);
    CHECK(e4.loads() == n);
    CHECK(e4.eval<int>("return 2;") == 2);
    CHECK(e4.loads() == n + 1);
    CHECK(e4.eval<int>(snip) == 5);  // its destructor runs when it is forgotten in turn
    CHECK(e4.eval<int>("return 4;") == 4);
    CHECK(e4.eval<int>("return 5;") == 5);
    CHECK(dtors == 3);

    if (e4.route() == nfceval::Engine::Route::jit) {
      std::printf("-- forget, jit: code that registers a thread_local destructor stays loaded\n");
      const char* tl = "struct D { int* p; ~D() { ++*p; } }; static thread_local D t{&dtors}; return t.p == &dtors;";
      e4.set_max_loaded(0);
      CHECK(e4.eval<bool>(tl));
      CHECK(!e4.forget<bool>(tl));
      CHECK(e4.eval<bool>(tl));
    }
  }

  std::printf("-- the same text again: after another object, another type, a flag, a prelude, a forget and an unbind\n");
  {
    nfceval::Engine e7;
    int a = 3, b = 4;
    double d = 1.5;
    const char* text = "v * 2\n#ifdef PLUS\n+ PLUS\n#endif";
    e7.bind("v", a);
    CHECK(e7.eval<long>(text) == 6);
    unsigned c = e7.compiles(), l = e7.loads();
    CHECK(e7.eval<long>(text) == 6);
    e7.bind("v", b);  // the same declaration: the same code
    CHECK(e7.eval<long>(text) == 8);
    CHECK(e7.compiles() == c && e7.loads() == l);
    e7.bind("v", d);
    CHECK(e7.eval<long>(text) == 3);
    CHECK(e7.loads() == l + 1);
    e7.bind("v", a);
    e7.bind("w", b);
    CHECK(e7.eval<long>(text) == 6);
    e7.add_flag("-DPLUS=1");
    CHECK(e7.eval<long>(text) == 7);
    e7.prelude("#undef PLUS\n#define PLUS 5");
    CHECK(e7.eval<long>(text) == 11);
    l = e7.loads();
    CHECK(e7.forget<long>(text));
    CHECK(e7.eval<long>(text) == 11);
    CHECK(e7.loads() == l + 1);
    CHECK(e7.eval<int>(text) == 11);  // another result type is another snippet
    CHECK(e7.loads() == l + 2);
    e7.unbind("v");
    bool refused = false;
    try {
      e7.eval<long>(text);
    } catch (const nfceval::CompileError&) {
      refused = true;
    }
    CHECK(refused);
  }

  if (eng.route() == nfceval::Engine::Route::jit) {
    std::printf("-- jit, adaptive: hot functions are compiled again, with the callee of a call through a pointer inlined\n");
    nfceval::Engine e5;
    e5.set_jit_adapt(50, 64);
    long n = 0, lim = 1000;
    e5.bind("n", n);
    e5.bind("lim", lim);
    e5.bind_fn("thrower", &thrower);
    e5.prelude("static long add1(long x) { return x + 1; }\nstatic long dbl(long x) { return 2 * x; }\n"
               "static long (*const tab[2])(long) = {add1, dbl};\n"
               "struct Shape { virtual long area(long) const = 0; virtual ~Shape() {} };\n"
               "struct Sq : Shape { long area(long x) const override { return x * x; } };\n"
               "struct Tri : Shape { long area(long x) const override { return x * x / 2; } };\n"
               "static const Shape* pick(long k) { static Sq s; static Tri t; return k & 1 ? (const Shape*)&t : &s; }\n"
               "static long chk(long x) { if (x < 0) throw std::runtime_error(\"negative\"); return x + 1; }\n"
               "static long (*const one[2])(long) = {chk, add1};\n"
               "typedef long (*WorkFn)(long);\n"
               "static long work(long k) { long (*f)(long) = tab[0]; long s = 0; for (long i = 0; i < k; ++i) s += f(i); return s; }\n");
    const char* ptr = "long (*f)(long) = tab[n & 1]; long s = 0; for (long i = 0; i < n; ++i) s += f(i); return s;";
    const char* virt = "const Shape* p = pick(n); long s = 0; for (long i = 0; i < n; ++i) s += p->area(i); return s;";
    // one callee while the counts run out (n is even), then the other one as well
    for (long k = 0; k < 60; ++k) {
      n = k < 30 ? 100 : 100 + k % 2;
      long a = 0, b = 0;
      for (long i = 0; i < n; ++i) a += n & 1 ? 2 * i : i + 1, b += n & 1 ? i * i / 2 : i * i;
      CHECK(e5.eval<long>(ptr) == a);
      CHECK(e5.eval<long>(virt) == b);
    }
    unsigned long again = e5.jit_tiered();
    CHECK(again > 0);
    std::printf("   %lu functions compiled again\n", again);

    std::printf("-- jit, adaptive: exceptions through code that was compiled again\n");
    const char* thr = "long s = 0; for (long i = 0; i < 100; ++i) s += one[0](lim - i); return s;";
    const char* caught = "long s = 0; try { for (long i = 0; i < 100; ++i) s += one[0](lim - i); } catch (const std::exception&) { s = -1; } return s;";
    const char* host = "long s = 0; for (long i = 0; i < 100; ++i) s += thrower(lim - i); return s;";
    for (int k = 0; k < 20; ++k) {
      CHECK(e5.eval<long>(thr) == 100 * 1001 - 4950);
      CHECK(e5.eval<long>(caught) == 100 * 1001 - 4950);
      CHECK(e5.eval<long>(host) == 100 * 1000 - 4950);
    }
    CHECK(e5.jit_tiered() > again);
    lim = 50;
    for (int k = 0; k < 3; ++k) {
      bool threw = false;
      try {
        e5.eval<long>(thr);
      } catch (const nfceval::RuntimeError& e) {
        threw = std::string(e.what()) == "negative";
      }
      CHECK(threw);
      CHECK(e5.eval<long>(caught) == -1);
      threw = false;
      try {
        e5.eval<long>(host);
      } catch (const nfceval::RuntimeError& e) {
        threw = std::string(e.what()) == "host: negative";
      }
      CHECK(threw);
    }

    std::printf("-- jit, adaptive: forget, and the snippet again\n");
    again = e5.jit_tiered();
    n = 100;
    CHECK(e5.forget<long>(ptr));
    CHECK(e5.jit_tiered() == again);  // those of a forgotten snippet stay counted
    for (int k = 0; k < 30; ++k) CHECK(e5.eval<long>(ptr) == 5050);
    CHECK(e5.jit_tiered() > again);

    std::printf("-- jit, adaptive: a function of the snippet gets hot in two threads at once\n");
    work_fn = e5.eval<WorkFn>("return &work;", "WorkFn");
    again = e5.jit_tiered();
    pthread_t t[2];
    long bad[2] = {-1, -1};
    for (int k = 0; k < 2; ++k) CHECK(pthread_create(&t[k], nullptr, &work_thread, &bad[k]) == 0);
    for (int k = 0; k < 2; ++k) pthread_join(t[k], nullptr);
    CHECK(bad[0] == 0 && bad[1] == 0);
    CHECK(e5.jit_tiered() > again);

    std::printf("-- jit, adaptive: errno, and code that runs in constructors and destructors\n");
    {
      nfceval::Engine e8;
      long ended = 0;
      e8.set_jit_adapt(20, 64);
      e8.bind("ended", ended);
      e8.prelude("#include <errno.h>\nstatic long up(long x) { return x + 1; }\nstatic long (*const ups[2])(long) = {up, up};\n"
                 "__attribute__((noinline)) static long spin(long k) { long s = 0; for (long i = 0; i < k; ++i) s += ups[k & 1](i); return s; }\n"
                 "__attribute__((noinline)) static long last(long k) { long s = 0; for (long i = 0; i < k; ++i) s += ups[k & 1](i); return s; }\n"
                 "struct Life { long at; long* out; Life() : at(0), out(nullptr) { for (int i = 0; i < 9; ++i) at += spin(10); }\n"
                 "  ~Life() { if (out) for (int i = 0; i < 9; ++i) *out += last(10); } };\nstatic Life life;\n");
      const char* text = "life.out = &ended; long bad = life.at != 9 * 55; for (int i = 0; i < 60; ++i) { errno = 77; bad += spin(10) != 55; bad += errno != 77; } return bad;";
      CHECK(e8.eval<long>(text) == 0);
      CHECK(e8.jit_tiered() > 0);
      CHECK(e8.forget<long>(text));  // the destructor's function gets hot while the code is being released
      CHECK(ended == 9 * 55);
    }

    std::printf("-- jit, adaptive off: nothing is compiled again\n");
    nfceval::Engine e6;
    e6.set_jit_adapt(0);
    e6.bind("n", n);
    for (int k = 0; k < 30; ++k) CHECK(e6.eval<long>("long s = 0; for (long i = 0; i < n; ++i) s += i; return s;") == 4950);
    CHECK(e6.jit_tiered() == 0);
  }

  if (failures) std::printf("%d check(s) failed\n", failures);
  else std::printf("all checks passed\n");
  return failures ? 1 : 0;
}
