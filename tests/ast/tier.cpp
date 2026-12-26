// Checks of the tier (docs/notes/ast.md, "Tiering") through the C++ API: which functions are compiled and when, that compiled code
// gives the interpreter's results and errors, and what happens when its assumptions fail (a wrong argument type, a function that is
// rebound, a division by zero, too deep a recursion), when a compile fails, and when a second State finds the code in the cache.
// It needs the nfcxx driver: tests/ast/run.sh sets NFCXX. Exit status 0 when every check passes.
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "nfcast.hpp"
#include "../../lib/eval/nfceval_build.hpp"

using nfcast::Rets;
using nfcast::State;
using nfcast::Thrown;
using nfcast::TierOptions;
using nfcast::Value;

static int failures = 0, checks = 0;
// NFCAST_TIER_JIT=il in the environment: every section runs on the route that writes the IL itself, which needs no driver (so a
// driver that fails does not fail a compile) and shares nothing by Merkle hash.
static const bool g_il = TierOptions::default_route() == TierOptions::Il;
#define CHECK(c)                                                       \
  do {                                                                 \
    ++checks;                                                          \
    if (!(c)) {                                                        \
      std::printf("FAIL line %d: %s\n", __LINE__, #c);                 \
      ++failures;                                                      \
    }                                                                  \
  } while (0)

// Runs CODE as a chunk named "test" and returns its results as text ("1,2.5,true"), or "ERR:" and the error message.
static std::string eval(State& S, const std::string& code) {
  std::string err;
  nfcast::Closure* cl = S.load(code, "test", &err);
  if (!cl) return "SYNTAX:" + err;
  Rets out;
  try {
    S.call(Value::function(cl), nullptr, 0, out);
  } catch (Thrown& t) {
    return "ERR:" + S.tostring(t.v);
  }
  std::string r;
  for (int i = 0; i < out.n; ++i) {
    if (i) r += ",";
    r += S.tostring(out.p[i]);
  }
  return r;
}

// The checks of whole functions run with the on-stack replacement of loops off, so that what they count is the functions; the section
// of its own turns it on.
static void tier_on(State& S, TierOptions::Mode mode, unsigned threshold, const std::string& cache, const std::string& driver = "") {
  TierOptions o;
  o.mode = mode;
  o.threshold = threshold;
  o.loop_threshold = threshold;
  o.cache_dir = cache;
  o.driver = driver;
  o.osr = false;
  S.enable_tier(o);
}

// A loop is compiled when it has run LOOPS iterations; a function when it has been called CALLS times (default: as often).
static void tier_osr_on(State& S, TierOptions::Mode mode, unsigned loops, const std::string& cache, unsigned calls = 0) {
  TierOptions o;
  o.mode = mode;
  o.threshold = calls ? calls : loops;
  o.loop_threshold = loops;
  o.cache_dir = cache;
  o.osr = true;
  S.enable_tier(o);
}

// The result of CODE in a State without a tier.
static std::string eval_plain(const std::string& code) {
  State P;
  P.open_libs();
  return eval(P, code);
}

static std::vector<std::string> g_dirs;  // the temporary directories, removed at the end

static std::string temp_dir(const char* what) {
  std::string t = std::string("/tmp/nfcast-tier-test-") + what + "-XXXXXX";
  char* buf = new char[t.size() + 1];
  std::memcpy(buf, t.c_str(), t.size() + 1);
  std::string r = mkdtemp(buf) ? buf : "";
  delete[] buf;
  if (!r.empty()) g_dirs.push_back(r);
  return r;
}

static void remove_dirs() {
  for (const std::string& d : g_dirs)
    if (d.compare(0, 10, "/tmp/nfcas") == 0) {
      int rc = std::system(("rm -rf '" + d + "'").c_str());
      (void)rc;
    }
}

// Natives with a tier signature (Native::tier_sig) and a side effect: each counts its calls in g_calls, so a check can tell a native that
// ran twice (an abandoned run whose calls were made again) from one that ran once.
static long g_calls = 0;
static long num_arg(const Value& v) { return v.t == nfcast::T_FLT ? static_cast<long>(v.d) : static_cast<long>(v.i); }
// bump(n): adds n to the count, returns it
static void nat_bump(State&, nfcast::Args a, Rets& r, nfcast::Native&) {
  g_calls += num_arg(a[0]);
  r.push(Value::integer(g_calls));
}
// boom(n): counts the call, then raises "boom" when n < 0
static void nat_boom(State& S, nfcast::Args a, Rets& r, nfcast::Native&) {
  ++g_calls;
  if (num_arg(a[0]) < 0) S.error(S.strv("boom"));
  r.push(Value::integer(num_arg(a[0])));
}
// liar(n): counts the call; returns n, as a float when n is odd (its signature says an integer)
static void nat_liar(State&, nfcast::Args a, Rets& r, nfcast::Native&) {
  ++g_calls;
  long n = num_arg(a[0]);
  r.push(n % 2 ? Value::number(static_cast<double>(n)) : Value::integer(n));
}
// note(n): counts the call, returns nothing
static void nat_note(State&, nfcast::Args, Rets&, nfcast::Native&) { ++g_calls; }
// cb(n): calls the script's global inner(n) and returns what it returns
static void nat_cb(State& S, nfcast::Args a, Rets& r, nfcast::Native&) {
  Value arg = a[0];
  Rets out;
  S.call(S.globals->get_str(S.str("inner")), &arg, 1, out);
  r.push(out.first());
}
static void reg_natives(State& S) {
  struct {
    const char* name;
    nfcast::NativeFn fn;
    const char* sig;
  } defs[] = {{"bump", nat_bump, "i>i"}, {"boom", nat_boom, "i>i"}, {"liar", nat_liar, "i>i"}, {"note", nat_note, "i>v"},
              {"cb", nat_cb, "i>i"}};
  for (const auto& d : defs) {
    nfcast::Native* n = S.new_native(d.fn, d.name);
    n->tier_sig = d.sig;
    S.globals->set_str(S, S.str(d.name), Value::function(n));
  }
}
// CODE in a State without a tier and in TIERED: the same results and the same count of native calls.
static void same_calls(State& tiered, const std::string& code, const char* what) {
  State P;
  P.open_libs();
  reg_natives(P);
  g_calls = 0;
  std::string a = eval(P, code);
  long ca = g_calls;
  g_calls = 0;
  std::string b = eval(tiered, code);
  long cb = g_calls;
  ++checks;
  if (a != b || ca != cb) {
    std::printf("FAIL %s:\n  interpreter: %s (%ld native calls)\n  tier:        %s (%ld native calls)\n", what, a.c_str(), ca, b.c_str(), cb);
    ++failures;
  }
}

static bool consistent(State& S) { return S.depth == 0 && S.top == S.stack && S.pcall_depth == 0 && S.cur == nullptr; }

// The same program in a State without a tier and in one with, at threshold 1: the same text out, error messages included.
static void same(State& plain, State& tiered, const std::string& code, const char* what) {
  std::string a = eval(plain, code), b = eval(tiered, code);
  ++checks;
  if (a != b) {
    std::printf("FAIL %s:\n  interpreter: %s\n  tier:        %s\n", what, a.c_str(), b.c_str());
    ++failures;
  }
}

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  std::string cache = temp_dir("cache");
  CHECK(!cache.empty());

  std::printf("-- off by default\n");
  if (!std::getenv("NFCAST_TIER")) {
    State S;
    S.open_libs();
    CHECK(S.tier == nullptr);
    CHECK(eval(S, "local function f(n) if n < 2 then return n end return f(n - 1) + f(n - 2) end return f(15)") == "610");
    CHECK(S.stats.tier_compiled == 0 && S.stats.tier_calls == 0 && S.stats.tier_compiles == 0);
    CHECK(S.tier_state(Value()) == "off");
  }

  std::printf("-- the first compile, recursion, counters\n");
  {
    State S;
    S.open_libs();
    tier_on(S, TierOptions::Sync, 3, cache);
    eval(S, "function fib(n) if n < 2 then return n end return fib(n - 1) + fib(n - 2) end");
    CHECK(eval(S, "return fib(1), fib(0)") == "1,0");      // two calls: below the threshold
    CHECK(S.stats.tier_compiled == 0 && S.stats.tier_calls == 0);
    CHECK(eval(S, "return fib(20)") == "6765");            // the third call compiles it; the calls it makes inside run as native code
    CHECK(S.stats.tier_compiled == 1 && S.stats.tier_compiles + S.stats.tier_cache_hits == 1);
    CHECK(S.stats.tier_calls > 0 && S.stats.tier_bailouts == 0 && S.stats.tier_failed == 0);
    std::uint64_t before = S.stats.tier_calls;
    CHECK(eval(S, "return fib(30)") == "832040");          // one entry: the whole recursion runs inside the native code
    CHECK(S.stats.tier_calls == before + 1);
    CHECK(eval(S, "return fib(10.0)") == "55.0");          // other argument types: not served, and interpreted
    CHECK(S.stats.tier_bailouts >= 1 && S.stats.tier_guard_misses >= 1);
    nfcast::Closure* cl = S.load("return fib", "test", nullptr);
    Rets o;
    S.call(Value::function(cl), nullptr, 0, o);
    CHECK(S.tier_state(o.first()).find("compiled i->i") != std::string::npos);
    CHECK(consistent(S));
  }

  std::printf("-- a self tail call is a loop: a deep tail recursion runs as native code in one entry, with no depth counted\n");
  {
    State S;
    S.open_libs();
    tier_on(S, TierOptions::Sync, 1, cache);
    CHECK(eval(S, "local function loop(n, acc) if n == 0 then return acc end return loop(n - 1, acc + 1) end return loop(1000000, 0)") == "1000000");
    CHECK(S.stats.tier_aborts == 0 && S.stats.tier_bailouts == 0 && S.stats.tier_compiled >= 1);
    CHECK(eval(S, "local function swap(a, b, n) if n == 0 then return a * 10 + b end return swap(b, a, n - 1) end return swap(1, 2, 301)") == "21");
    CHECK(S.stats.tier_aborts == 0 && S.stats.tier_bailouts == 0);
    CHECK(eval(S, "local function f(n, acc) if n == 0 then return acc end return f(n - 1, acc // (n - 3)) end return f(10, 1)")
              .compare(0, 4, "ERR:") == 0);                  // the division fails in the loop: abandoned, the interpreter's error
    CHECK(S.stats.tier_aborts >= 1);
    CHECK(consistent(S));
    std::uint64_t aborts = S.stats.tier_aborts;
    CHECK(eval(S, "local function g(n, x) if n == 0 then return x end return g(n - 1, x * 1.5) end return g(40, 1)") == eval_plain(
              "local function g(n, x) if n == 0 then return x end return g(n - 1, x * 1.5) end return g(40, 1)"));
    CHECK(S.stats.tier_aborts == aborts);
    CHECK(consistent(S));
  }
  {
    // (f(n)) is not a tail call (the interpreter counts its depth): both the interpreter and the tier say `stack overflow`
    State P, S;
    P.open_libs();
    S.open_libs();
    tier_on(S, TierOptions::Sync, 1, cache);
    const char* deep_paren = "local function d(n) if n == 0 then return 0 end return (d(n - 1)) end return d(3000)";
    same(P, S, deep_paren, "a parenthesized call is not a tail call");
    CHECK(eval(S, deep_paren).compare(0, 4, "ERR:") == 0);
    same(P, S, "local function d(n) if n == 0 then return 0 end return d(n - 1) end return d(3000)", "a tail call is not counted");
    CHECK(consistent(S));
  }

  std::printf("-- a float to an integer kernel\n");
  {
    State S;
    S.open_libs();
    tier_on(S, TierOptions::Sync, 2, cache);
    CHECK(eval(S, "function sq(n) return n * n end return sq(3)") == "9");
    CHECK(S.stats.tier_compiled == 0);                      // one call: not hot yet
    CHECK(eval(S, "return sq(3)") == "9");
    CHECK(S.stats.tier_compiled == 1 && S.stats.tier_calls == 1);
    CHECK(eval(S, "return sq(4), sq(5)") == "16,25");
    CHECK(S.stats.tier_calls == 3 && S.stats.tier_bailouts == 0);
    CHECK(eval(S, "return sq(2.5)") == "6.25");            // a float: the integer code is not used, the interpreter answers
    CHECK(S.stats.tier_bailouts == 1 && S.stats.tier_guard_misses == 1 && S.stats.tier_aborts == 0);
    CHECK(S.stats.tier_calls == 3 && S.stats.tier_compiled == 1);
    CHECK(eval(S, "return sq(1.5)") == "2.25");            // the second float call makes the function hot for floats: a version for them
    CHECK(S.stats.tier_compiled == 2 && S.stats.tier_calls == 4 && S.stats.tier_bailouts == 1);
    CHECK(eval(S, "return sq(2.5), sq(3)") == "6.25,9");
    CHECK(S.stats.tier_calls == 6 && S.stats.tier_bailouts == 1);
    CHECK(eval(S, "return sq(true)") == "ERR:test:1: attempt to perform arithmetic on a boolean value (local 'n')");
    CHECK(eval(S, "return sq()").compare(0, 4, "ERR:") == 0);   // a missing argument
    CHECK(eval(S, "return sq('3')") == "9");                // a string: the interpreter converts it
    CHECK(S.stats.tier_calls == 6);
    CHECK(consistent(S));
  }

  std::printf("-- a number that is an integer or a float as the run goes\n");
  {
    State S;
    S.open_libs();
    tier_on(S, TierOptions::Sync, 1, cache);
    auto state = [](State& St, const char* name) {
      nfcast::Closure* c = St.load(std::string("return ") + name, "test", nullptr);
      Rets r;
      St.call(Value::function(c), nullptr, 0, r);
      return St.tier_state(r.first());
    };
    eval(S, "function acc(n, x) local s = 0 for i = 1, n do s = s + x end return s end");
    CHECK(eval(S, "return acc(4, 0.5)") == "2.0");                  // the sum starts as an integer and becomes a float
    CHECK(S.stats.tier_compiled == 1 && S.stats.tier_calls == 1 && S.stats.tier_bailouts == 0);
    CHECK(eval(S, "return acc(0, 0.5), math.type(acc(0, 0.5))") == "0,integer");   // the loop does not run: the result is still the integer
    CHECK(S.stats.tier_calls == 3);
    CHECK(eval(S, "return math.type(acc(3, 2)), math.type(acc(3, 2.0)), acc(3, 2), acc(3, 2.0)") == "integer,float,6,6.0");
    CHECK(state(S, "acc").find("compiled if->n") != std::string::npos);   // n: an integer or a float
    CHECK(state(S, "acc").find("compiled ii->i") != std::string::npos);   // with integers only it stays an integer
    CHECK(S.stats.tier_bailouts == 0 && S.stats.tier_aborts == 0);
    // an integer that wraps, then a float
    CHECK(eval(S, "function wr(n) local s = 9223372036854775807 for i = 1, n do s = s + 1 end if n > 3 then s = s + 0.5 end return s end return wr(2), wr(4)") ==
          "-9223372036854775807,-9.2233720368548e+18");
    CHECK(state(S, "wr").find("compiled i->n") != std::string::npos);
    // a parameter that is given a float: it is a number of either kind inside, and an integer on the way in
    CHECK(eval(S, "function pm(a) local x = a x = x + 1 x = x + 0.5 return x end return pm(1), pm(1.5)") == "2.5,3.0");
    CHECK(state(S, "pm").find("compiled i->n") != std::string::npos && state(S, "pm").find("compiled f->f") != std::string::npos);
    // the result of a call that is a number of either kind, passed on to a callee that then has a parameter of that type
    CHECK(eval(S, "function f2(x) if x > 5 then return x * 0.5 end return x end function g2(x) return f2(x) + f2(x + 5) end return g2(1), g2(2), g2(10)") == "4.0,5.5,12.5");
    CHECK(state(S, "g2").find("compiled i->n") != std::string::npos);
    // bitwise operators on it: a float with an integer value is converted, any other float abandons the run
    CHECK(eval(S, "function bits(a, b) local x = a if b > 0 then x = x + 0.0 end return (x & 7) + (x << 2) end return bits(5, 0), bits(5, 1), bits(-3, 2)") == "25,25,-7");
    CHECK(state(S, "bits").find("compiled ii->i") != std::string::npos);
    CHECK(eval(S, "function half(a, b) local x = 1 if b > 0 then x = a / 2 end return x & 1 end return half(5, 0), half(4, 1)") == "1,0");
    std::uint64_t ab = S.stats.tier_aborts, calls = S.stats.tier_calls;
    CHECK(eval(S, "return pcall(half, 5, 1)") == "false,test:1: number (local 'x') has no integer representation");
    CHECK(S.stats.tier_aborts == ab + 1 && S.stats.tier_calls == calls);   // the compiled code started, found 2.5, and left it to the interpreter
    // `//` and `%` of two integers at run time by zero: the interpreter's error; with a float on either side there is none
    CHECK(eval(S, "function dd(a, b, c) local x = a local y = b if c then x = 1.5 y = 0 end return x // y end return dd(7, 2, false), dd(7, 2, true), dd(7, 0, true)") == "3,inf,inf");
    ab = S.stats.tier_aborts;
    CHECK(eval(S, "return pcall(dd, 7, 0, false)") == "false,test:1: attempt to divide by zero");
    CHECK(S.stats.tier_aborts == ab + 1);
    CHECK(eval(S, "function mm(a, b, c) local x = a local y = b if c then x = 1.5 y = 0 end return x % y end return mm(7, 4, false), pcall(mm, 7, 0, false)") ==
          "3,false,test:1: attempt to perform 'n%0'");
    CHECK(consistent(S));
    // a call made while a variable still had the type it was later widened from does not stand in the way: h(F) is not a kernel, h(N) is
    CHECK(eval(S, "function h3(a) return a & 3 end function g3(c) local x = 2.0 local r = h3(x) if c then x = 3 end return h3(x) + r end return g3(true), g3(false)") == "5,4");
    CHECK(state(S, "g3").find("compiled b->i") != std::string::npos);
    CHECK(consistent(S));
  }

  std::printf("-- mutual recursion, calls through upvalues and globals, numeric free variables\n");
  {
    State S;
    S.open_libs();
    tier_on(S, TierOptions::Sync, 1, cache);
    eval(S, "function iseven(n) if n == 0 then return true end return isodd(n - 1) end\n"
            "function isodd(n) if n == 0 then return false end return iseven(n - 1) end");
    CHECK(eval(S, "return iseven(10), isodd(10), iseven(7)") == "true,false,false");
    CHECK(S.stats.tier_compiled >= 1 && S.stats.tier_calls >= 3 && S.stats.tier_bailouts == 0);
    CHECK(eval(S, "local k = 3 local function add(x) return x + k end local function f(x) return add(x) * 2 end return f(1), f(2), f(3)") == "8,10,12");
    CHECK(eval(S, "BASE = 10 function g(x) return x + BASE end return g(1), g(2)") == "11,12");
    std::uint64_t calls = S.stats.tier_calls, bail = S.stats.tier_bailouts;
    CHECK(eval(S, "BASE = 20 return g(1)") == "21");        // a global changed: the value is read again at each entry
    CHECK(S.stats.tier_calls == calls + 1 && S.stats.tier_bailouts == bail);
    CHECK(eval(S, "BASE = 0.5 return g(1)") == "1.5");      // ... but its type is part of what the code assumed
    CHECK(S.stats.tier_bailouts == bail + 1);
    CHECK(eval(S, "BASE = nil return pcall(g, 1)").compare(0, 5, "false") == 0);
    CHECK(consistent(S));
  }

  std::printf("-- mutual tail calls between kernels are jumps: a deep chain runs as native code in one entry, with no depth counted\n");
  {
    State S, P;
    S.open_libs();
    P.open_libs();
    tier_on(S, TierOptions::Sync, 1, cache);
    const char* evenodd = "local is_even, is_odd\n"
                          "function is_even(n) if n == 0 then return true end return is_odd(n - 1) end\n"
                          "function is_odd(n) if n == 0 then return false end return is_even(n - 1) end\n";
    CHECK(eval(S, std::string(evenodd) + "return is_even(1000000), is_odd(1000001), is_even(7)") == "true,true,false");
    CHECK(S.stats.tier_aborts == 0 && S.stats.tier_bailouts == 0 && S.stats.tier_calls == 3);
    CHECK(consistent(S));
    // an accumulator that is a number of either kind (an integer until a float is added to it), passed along the chain
    const char* acc = "local ka, kb\n"
                      "function ka(n, acc) if n == 0 then return acc end if n % 2 == 0 then acc = acc + 0.5 end return kb(n - 1, acc) end\n"
                      "function kb(n, acc) if n == 0 then return acc end return ka(n - 1, acc + 1) end\n";
    std::uint64_t aborts = S.stats.tier_aborts, calls = S.stats.tier_calls;
    CHECK(eval(S, std::string(acc) + "return ka(300000, 0), ka(300001, 0), ka(4, 0), ka(3, 1.0)") ==
          eval_plain(std::string(acc) + "return ka(300000, 0), ka(300001, 0), ka(4, 0), ka(3, 1.0)"));
    CHECK(S.stats.tier_aborts == aborts && S.stats.tier_calls > calls);
    // float-only arguments all the way: the same chain, every step a jump
    const char* fl = "local fa, fb\n"
                     "function fa(n, x) if n == 0 then return x end return fb(n - 1, x * 1.0000001 + 0.25) end\n"
                     "function fb(n, x) if n == 0 then return x end return fa(n - 1, x - 0.125) end\n";
    CHECK(eval(S, std::string(fl) + "return fa(200000, 1.5)") == eval_plain(std::string(fl) + "return fa(200000, 1.5)"));
    CHECK(S.stats.tier_aborts == aborts);
    CHECK(consistent(S));
    // a chain whose step raises an error: the interpreter's error, message and position, at the end of the chain
    const char* bad = "local ha, hb\n"
                      "function ha(n, z) if n == 0 then return n // z end return hb(n - 1, z) end\n"
                      "function hb(n, z) if n == 0 then return n // z end return ha(n - 1, z) end\n";
    same(P, S, std::string(bad) + "return ha(200001, 0)", "a mutual tail chain that divides by zero at its end");
    same(P, S, std::string(bad) + "return ha(200000, 2)", "a mutual tail chain that ends without an error");
    CHECK(S.stats.tier_aborts >= 1);
    CHECK(consistent(S));
    // a non-tail call inside the chain counts depth as it always did: the same answer, and the same `stack overflow`
    const char* mixed = "local ca, cb\n"
                        "function ca(n) if n == 0 then return 0 end return cb(n - 1) end\n"
                        "function cb(n) if n == 0 then return 0 end return 1 + ca(n - 1) end\n";
    same(P, S, std::string(mixed) + "return ca(1000)", "a chain with calls that count depth, within the limit");
    same(P, S, std::string(mixed) + "return ca(3000)", "a chain with calls that count depth, past the limit");
    CHECK(consistent(S));
  }

  std::printf("-- a function rebound after it was compiled\n");
  {
    State S;
    S.open_libs();
    tier_on(S, TierOptions::Sync, 1, cache);
    CHECK(eval(S, "local function f(x) return x + 1 end local function g(x) return f(x) * 2 end\n"
                  "local a, b = g(1), g(2)\n"
                  "f = function(x) return x + 100 end\n"
                  "local c = g(1)\n"
                  "f = function(x) return x * 3 end\n"
                  "return a, b, c, g(1), g(5)") == "4,6,202,6,30");
    CHECK(S.stats.tier_bailouts >= 2);
    // a global rebound to a function that is not a kernel
    CHECK(eval(S, "function h(x) return x - 1 end function k(x) return h(x) + h(x) end\n"
                  "local a = k(10)\n"
                  "h = function(x) return tostring(x) end\n"
                  "return a, k(10)") == "18,20");   // a string result is converted by the interpreter's addition
    // closures of one function with different upvalues: the code reads each closure's own
    CHECK(eval(S, "local function make(k) return function(x) return x * k end end\n"
                  "local m2, m3 = make(2), make(3)\n"
                  "local cur = m2\n"
                  "local function call(x) return cur(x) end\n"
                  "local a, b = call(10), call(20)\n"
                  "cur = m3\n"
                  "local c = call(10)\n"
                  "cur = make(1.5)\n"
                  "return a, b, c, call(10), call(2)") == "20,40,30,15.0,3.0");
    CHECK(consistent(S));
  }

  std::printf("-- the interpreter's results and errors, compared\n");
  {
    State plain, tiered;
    plain.open_libs();
    tiered.open_libs();
    tier_on(tiered, TierOptions::Sync, 1, cache);
    const char* progs[] = {
        // wraparound
        "local function f(a, b) return a * b, a + b, a - b end local function g(a, b) return a * b end local function h(a, b) return a + b end "
        "return g(math.maxinteger, 2), g(math.mininteger, -1), g(3037000500, 3037000500), h(math.maxinteger, 1), h(math.mininteger, -1)",
        "local function n(a) return -a end return n(math.mininteger), n(5), n(2.5)",
        "local function s(n) local x = math.maxinteger - 2 for i = 1, n do x = x + 1 end return x end return s(1), s(5), s(100)",
        // division, modulo, floor division and their zero cases
        "local function d(a, b) return a // b end local function m(a, b) return a % b end return d(7, 2), d(-7, 2), d(7, -2), d(7.0, 2), d(1, 0.0), d(math.mininteger, -1), m(7, 3), m(-7, 3), m(7, -3), m(5.5, 2), m(1, math.huge), m(math.mininteger, -1)",
        "local function d(a, b) return a // b end d(1, 1) return d(1, 0)",
        "local function d(a, b)\n  return a // b\nend\nd(1, 1)\nd(2, 1)\nreturn d(1, 0)",
        "local function m(a, b)\n  return a %\n    b\nend\nm(1, 1)\nreturn m(1, 0)",
        "local function d(a, b) return a // b end d(1.0, 1) return d(1.0, 0), d(1, 0.0)",
        "local function f(n) local s = 0 for i = 1, n do s = s + 10 // (3 - i) end return s end return pcall(f, 2), pcall(f, 3), pcall(f, 4)",
        // loops: bounds of every kind
        "local function f(a, b, c) local n = 0 for i = a, b, c do n = n + 1 end return n end return f(1, 10, 1), f(10, 1, -1), f(1, 3.5, 1), f(1, 0, 1), f(math.maxinteger - 2, math.maxinteger, 1), f(1, 2, 0.25), f(1, math.huge, math.maxinteger)",
        "local function f(a, b, c) local n = 0 for i = a, b, c do n = n + 1 end return n end return pcall(f, 1, 10, 0), pcall(f, 1.0, 10, 0)",
        // a NaN start or limit: a float loop runs its body once; an integer loop with a NaN limit runs down to the smallest integer
        "local function f(a, b, c) local n = 0 for i = a, b, c do n = n + 1 if n > 5 then break end end return n end local nan = 0 / 0 "
        "return f(nan, 3.0, 1.0), f(1.0, nan, 1.0), f(1, nan, 1), f(1, nan, -1), f(nan, 3.0, -1.0), f(1, 3, nan), f(3, nan, -2), f(1, 3.0, 1), f(4, 1, -1.0)",
        "local function f(n) local x = 0.0 for i = 1, n do x = x + i / 2 end return x end return f(0), f(1), f(10), f(100000)",
        // comparisons between integers and floats
        "local function lt(a, b) return a < b end local function le(a, b) return a <= b end return lt(1, 1.5), lt(2^53, 2^53 + 1), lt(9007199254740993, 9007199254740992.0), le(math.maxinteger, 2^63), lt(math.mininteger, -2^63), lt(0/0, 1), le(1, 0/0)",
        "local function e(a, b) return a == b end return e(1, 1.0), e(2^53, 2^53 + 1), e(math.maxinteger, math.maxinteger + 0.0), e(0/0, 0/0), e(true, true)",
        // no parameters; a function without a result called as a statement; a boolean global
        "local function k() return 42 end local function k2() local s = 0 for i = 1, 10 do s = s + i end return s end return k(), k2(), k() + k2()",
        "local function v(n) local s = 0 for i = 1, n do s = s + i end end local function w(n) v(n) v(n + 1) return n end return w(3), w(4.5), w(0)",
        "ok = true local function f(x) if ok then return x end return -x end local a, b = f(1), f(2) ok = false local c = f(3) ok = 0 return a, b, c, pcall(f, 4)",
        // the same variable twice on the left: the interpreter stores right to left, so the first value wins
        "local function f(a, b) local x = 0 x, x = a, b return x end local function g(a, b, c) local x, y = 0, 0 x, y, x = a, b, c return x * 100 + y end "
        "return f(1, 2), f(1.5, 2.5), g(1, 2, 3), g(1.5, 2.5, 3.5)",
        // every comparison of integers around 2^53 and 2^63 with floats, in both orders
        "local function lt(a, b) return a < b end local function le(a, b) return a <= b end local function gt(a, b) return a > b end "
        "local function ge(a, b) return a >= b end local function eq(a, b) return a == b end local function ne(a, b) return a ~= b end "
        "local ints = {0, 1, -1, 9007199254740991, 9007199254740992, 9007199254740993, 9007199254740995, 4611686018427387904, 9223372036854775807, "
        "-9223372036854775807 - 1, -9007199254740993, -9007199254740992} "
        "local flts = {0.0, 0.5, -0.5, 1.0, 9007199254740992.0, 9007199254740994.0, 9223372036854775808.0, -9223372036854775808.0, 1e300, -1e300, 1/0, -1/0} "
        "local out = {} local function t(b) out[#out + 1] = b and 'T' or 'F' end "
        "for i = 1, #ints do for j = 1, #flts do local a, b = ints[i], flts[j] "
        "t(lt(a, b)) t(le(a, b)) t(gt(a, b)) t(ge(a, b)) t(eq(a, b)) t(ne(a, b)) t(lt(b, a)) t(le(b, a)) t(gt(b, a)) t(ge(b, a)) t(eq(b, a)) t(ne(b, a)) end end "
        "return table.concat(out)",
        // shifts and bits
        "local function s(x, n) return x << n, x >> n end local function l(x, n) return x << n end local function r(x, n) return x >> n end return l(1, 63), l(1, 64), l(1, -1), r(-1, 1), r(-1, 64), l(1.0, 2), pcall(l, 1.5, 1)",
        // booleans, and/or/not
        "local function f(a, b, c) if a < b and b < c or a == c then return 1 elseif not (a < c) then return 2 end return 3 end return f(1, 2, 3), f(3, 2, 1), f(1, 3, 2), f(2, 2, 2), f(1.5, 2, 3)",
        "local function f(x) return x > 0 and x < 10 end return f(5), f(-1), f(50), f(5.5)",
        // wrong arguments, a result and a variable of either kind, and a shape that is not a kernel
        "local function f(n) if n < 2 then return n end return f(n - 1) + f(n - 2) end return pcall(f), pcall(f, 'x'), pcall(f, {}), f(10), f(10.0)",
        "local function f(n) local x = 0 for i = 1, n do x = x + 0.5 end return x end return f(3), f(0)",
        "local function f(n) if n > 0 then return n end return 0.5 end return f(1), f(0), math.type(f(1)), math.type(f(0))",
        "local function f(n) return n, n end return f(1)",
        // deep recursion, at and beyond the interpreter's limit
        "local function d(n) if n == 0 then return 0 end return 1 + d(n - 1) end return d(10), d(1000), pcall(d, 100000)",
        "local function d(n) if n == 0 then return 0 end return 1 + d(n - 1) end local r = {} for n = 1490, 1505 do r[#r + 1] = tostring(select(2, pcall(d, n))) end return table.concat(r, ' ')",
        "local function d(n) if n == 0 then return 0 end return 1 + d(n - 1) end return d(1400)",
        "local function a(n) if n == 0 then return 0 end return 1 + b(n - 1) end function b(n) if n == 0 then return 0 end return 1 + a(n - 1) end return a(100), pcall(a, 5000)",
        // a NaN made from constants prints the same (its sign is the processor's, not the C compiler's)
        "local function n0() return 0.0 / 0.0 end local function n1(a) local z = 0.0 return a / z - a / z end local function n2() local z = 0.0 return z / z end "
        "local function n3() return 1e308 * 10 - 1e308 * 10 end return n0(), n1(1.0), n2(), n3(), n0() ~= n0()",
        // numbers that are an integer or a float as the run goes: accumulators, results, parameters, calls, bitwise operators, comparisons
        "local function sum(n, x) local s = 0 for i = 1, n do s = s + x end return s end return sum(10, 0.5), sum(10, 2), sum(0, 0.5), sum(3, 1.5), math.type(sum(0, 0.5)), math.type(sum(2, 0.5)), math.type(sum(2, 2))",
        "local function mix(a, b) local r = a if b > 2 then r = r * 1.5 end return r end return mix(3, 1), mix(3, 5), mix(4.5, 5), mix(4.5, 1), math.type(mix(4, 1))",
        "local function collatz(n) local steps = 0 while n ~= 1 do if n % 2 == 0 then n = n // 2 else n = 3 * n + 1 end steps = steps + 1 end return steps end return collatz(27), collatz(97)",
        "local function area(n) local acc = 0 for i = 1, n do acc = acc + i / 2 if acc > 100 then acc = acc // 3 end end return acc end return area(10), area(50), area(0), math.type(area(0))",
        "local function bits(a, b, k) local x = a if b > 0 then x = x + 0.0 end if k == 1 then return x & 7 end if k == 2 then return ~x end if k == 3 then return x << 2 end return x | b end "
        "local r = {} for k = 1, 4 do r[#r + 1] = tostring(bits(5, 0, k)) .. ' ' .. tostring(bits(5, 1, k)) .. ' ' .. tostring(bits(-3, 2, k)) .. ' ' .. tostring(select(2, pcall(bits, 5.5, 1, k))) end return table.concat(r, ';')",
        "local function half(a, b) local x = 1 if b > 0 then x = a / 2 end return x & 1 end return half(5, 0), half(4, 1), pcall(half, 5, 1)",
        "local function divn(a, b, k) local x = a if b > 100 then x = x + 0.5 end if k == 1 then return x // b end return x % b end "
        "return divn(7, 2, 1), pcall(divn, 7, 0, 1), divn(7, 200, 1), divn(-7, 0.0, 1), divn(math.mininteger, -1, 1), divn(7, 2, 2), pcall(divn, 7, 0, 2), divn(7, 200, 2), divn(math.mininteger, -1, 2), divn(-7, 0.0, 2) ~= divn(-7, 0.0, 2)",
        "local function cmpn(a, b, k) local x = a if b then x = 2^53 end if k == 1 then return x < 9007199254740993 end if k == 2 then return x == 9007199254740992 end "
        "if k == 3 then return x >= 9007199254740993 end if k == 4 then return 9007199254740993 > x end return x ~= 3 end "
        "local r = {} for k = 1, 5 do r[#r + 1] = tostring(cmpn(1, false, k)) .. tostring(cmpn(1, true, k)) .. tostring(cmpn(9007199254740993, true, k)) .. tostring(cmpn(9007199254740993, false, k)) end return table.concat(r, ' ')",
        "local function lim(n, k) local m = n if k then m = n + 0.5 end local c = 0 for i = 1, m do c = c + i end return c end return lim(3, false), lim(3, true), lim(0, true), lim(1, false)",
        "local function lv(n) local t = 0 for i = 1, n do if i == 2 then i = i + 0.5 end t = t + i end return t end return lv(3), lv(1), lv(0)",
        "local function f2(x) if x > 5 then return x * 0.5 end return x end local function g2(x) local t = f2(x) + f2(x + 5) return t end return g2(1), g2(2.5), g2(10), f2(2), f2(6), math.type(g2(1))",
        "local function rec(n, acc) if n == 0 then return acc end if n % 3 == 0 then return rec(n - 1, acc + 0.25) end return rec(n - 1, acc + 1) end return rec(10, 0), rec(9, 0), rec(0, 5), rec(3, 1.0), math.type(rec(0, 5)), math.type(rec(1, 5))",
        "function ev(n, a) if n == 0 then return a end return od(n - 1, a + 1) end function od(n, a) if n == 0 then return a * 2 end return ev(n - 1, a + 0.5) end return ev(5, 0), ev(4, 1), od(3, 0), ev(0, 7), od(0, 7), math.type(ev(0, 7)), math.type(ev(1, 7))",
        "local function h(a) return a & 3 end local function g(c) local x = 2.0 local r = h(x) if c then x = 3 end return h(x) + r end return g(true), g(false)",
        "local function negz(n) local s = 0 for i = 1, n do s = s - 0.0 end return -s end return negz(3), negz(0), math.type(negz(0))",
        "local function ao(a, b) local x = a if b then x = x + 0.5 end return (x and 7) + (x or 9) end return ao(1, false), ao(1, true)",
        "local function sw(a, b) local x, y = a, b if a < b then x, y = y + 0.5, x end return x * 10 + y end return sw(1, 2), sw(2, 1), sw(1.5, 2)",
        "local function dd(a, b, c) local x = a local y = b if c then x = 1.5 y = 0 end return x // y end return dd(7, 2, false), pcall(dd, 7, 0, false), dd(7, 2, true), pcall(dd, 7, 0, true)",
        "local function t1(a, b) local x = a if b then x = 0.5 end return -x end local function t2(a, b) local x = a if b then x = 0.5 end return x ^ 2 end local function t3(a, b) local x = a if b then x = 0.5 end return x // 1 end "
        "return t1(3, false), t1(3, true), t2(3, false), t2(3, true), t3(3, false), t3(3, true), t3(-3, true)",
        "local function big(a, b) local x = a if b then x = x + 0.0 end return x == a end local function big2(a, b) local x = a if b then x = x + 0.0 end return x < a + 1 end "
        "return big(9007199254740993, false), big(9007199254740993, true), big(math.maxinteger, true), big2(9007199254740993, true), big2(9007199254740993, false), big2(math.maxinteger, true)",
        // every comparison between integers and floats around 2^53 and 2^63 when both operands are numbers of either kind (an integer in
        // one, a float in the other, as the run goes), in both orders
        "local function ca(a, b, c) local x, y = a, b if c then x = x + 0.5 y = 0 end local r = 0 "
        "if x < y then r = r + 1 end if x <= y then r = r + 2 end if x > y then r = r + 4 end if x >= y then r = r + 8 end "
        "if x == y then r = r + 16 end if x ~= y then r = r + 32 end return r end "
        "local function cb(a, b, c) local x, y = a, b if c then x = 0 y = y + 0.5 end local r = 0 "
        "if x < y then r = r + 1 end if x <= y then r = r + 2 end if x > y then r = r + 4 end if x >= y then r = r + 8 end "
        "if x == y then r = r + 16 end if x ~= y then r = r + 32 end return r end "
        "local ints = {0, 1, -1, 9007199254740991, 9007199254740992, 9007199254740993, 9007199254740995, 4611686018427387904, 9223372036854775807, "
        "-9223372036854775807 - 1, -9007199254740993, -9007199254740992} "
        "local flts = {0.0, 0.5, -0.5, 1.0, 9007199254740992.0, 9007199254740994.0, 9223372036854775808.0, -9223372036854775808.0, 1e300, -1e300, 1/0, -1/0, 0/0} "
        "local out = {} for i = 1, #ints do for j = 1, #flts do out[#out + 1] = ca(ints[i], flts[j], false) out[#out + 1] = cb(flts[j], ints[i], false) "
        "out[#out + 1] = ca(ints[i], ints[j] or 0, false) out[#out + 1] = ca(flts[j], flts[i] or 0.5, false) end end return table.concat(out, ',')",
        // floats: the mandelbrot iteration and integration
        "local function m(cx, cy, k) local x, y, i = 0.0, 0.0, 0 while i < k and x * x + y * y <= 4.0 do x, y = x * x - y * y + cx, 2.0 * x * y + cy i = i + 1 end return i end return m(0, 0, 20), m(1, 1, 20), m(-0.75, 0.1, 100), m(0.3, 0.5, 100)",
        "local s = 0.5 local function f(x) return s * x * x end local function g(n) local t = 0.0 for i = 1, n do t = t + f(i) end return t end return g(10), g(100)",
    };
    for (const char* p : progs) same(plain, tiered, p, p);
    CHECK(tiered.stats.tier_calls > 20);
    CHECK(tiered.stats.tier_aborts >= 4);                  // the errors above were found by running the compiled code first
    CHECK(consistent(plain) && consistent(tiered));
    // the tier did not change what the interpreter did on its own: no stray state in the two Statess
    CHECK(eval(plain, "return 1 + 1") == "2" && eval(tiered, "return 1 + 1") == "2");
  }

  std::printf("-- the error texts and positions\n");
  {
    State S;
    S.open_libs();
    tier_on(S, TierOptions::Sync, 1, cache);
    CHECK(eval(S, "local function d(a, b)\n  return a // b\nend\nd(1, 1)\nreturn d(1, 0)") == "ERR:test:2: attempt to divide by zero");
    CHECK(S.stats.tier_aborts == 1);
    CHECK(consistent(S));
    CHECK(eval(S, "local function m(a, b)\n  return\n    a % b\nend\nm(1, 1)\nreturn m(1, 0)") == "ERR:test:3: attempt to perform 'n%0'");
    CHECK(eval(S, "local function f(a, b, c) local n = 0 for i = a, b, c do n = n + 1 end return n end f(1, 2, 1) return f(1, 5, 0)") ==
          "ERR:test:1: 'for' step is zero");
    CHECK(consistent(S));
    // a traceback names the frames of the interpreter's re-run
    std::string err;
    nfcast::Closure* cl = S.load("local function inner(a, b) return a // b end\nlocal function outer(a, b) return inner(a, b) end\nouter(1, 1)\nouter(1, 0)", "test", &err);
    Rets out;
    std::size_t depth = 0;
    try {
      S.call(Value::function(cl), nullptr, 0, out);
    } catch (Thrown& t) {
      depth = t.trace.size();
    }
    CHECK(depth == 3);                                       // inner, outer, main chunk
    CHECK(consistent(S));
  }

  std::printf("-- loops count towards the threshold; a function that is not a kernel is left alone\n");
  {
    State S;
    S.open_libs();
    tier_on(S, TierOptions::Sync, 100, cache);
    CHECK(eval(S, "function work(n) local s = 0 for i = 1, n do s = s + i end return s end return work(10000)") == "50005000");
    CHECK(S.stats.tier_compiled == 1 && S.stats.tier_calls == 0);   // compiled during that call, which went on in the interpreter
    CHECK(eval(S, "return work(10)") == "55");
    CHECK(S.stats.tier_calls == 1);                                // the next call uses it
    CHECK(eval(S, "function t1(n) local t = {} for i = 1, n do t[i] = i end return #t end for i = 1, 200 do t1(3) end return t1(5)") == "5");
    CHECK(S.stats.tier_ineligible == 1);                            // counted once, however often it is looked at
    CHECK(eval(S, "function t2(n) local s = 0 for i = 1, n do s = s + 1 end print = print return s end for i = 1, 300 do t2(1) end return t2(2)") == "2");
    CHECK(S.stats.tier_ineligible == 2);
    nfcast::Closure* cl = S.load("return t1, work", "test", nullptr);
    Rets o;
    S.call(Value::function(cl), nullptr, 0, o);
    CHECK(S.tier_state(o.p[0]).find("ineligible") != std::string::npos);
    CHECK(S.tier_state(o.p[1]).find("compiled i->i") != std::string::npos);
    CHECK(consistent(S));
  }

  std::printf("-- signatures, versions, and a function that keeps failing\n");
  {
    State S;
    S.open_libs();
    tier_on(S, TierOptions::Sync, 1, cache);
    eval(S, "function id(x) return x end");
    CHECK(eval(S, "return id(1), id(1.5), id(true), id(2), id(2.5)") == "1,1.5,true,2,2.5");
    CHECK(S.stats.tier_compiled == 3 && S.stats.tier_calls == 5);
    // a kernel that divides by a variable that is zero every time: the compiled code is abandoned each time, then given up on
    eval(S, "function z(a, b) return a // b end");
    for (int i = 0; i < 40; ++i) eval(S, "pcall(z, 1, 0)");
    CHECK(S.stats.tier_aborts >= 8 && S.stats.tier_aborts < 40);   // after enough failures it stops trying
    nfcast::Closure* cl = S.load("return z", "test", nullptr);
    Rets o;
    S.call(Value::function(cl), nullptr, 0, o);
    CHECK(S.tier_state(o.first()).find("abandoned") != std::string::npos);
    CHECK(eval(S, "return z(7, 2)") == "3");                        // still correct
    CHECK(consistent(S));
  }

  std::printf("-- at most four versions of a function; operands that can fail keep their order\n");
  {
    State S;
    S.open_libs();
    tier_on(S, TierOptions::Sync, 1, cache);
    eval(S, "function two(a, b) return a + b end");
    CHECK(eval(S, "return two(1, 2), two(1, 2.5), two(1.5, 2), two(1.5, 2.5)") == "3,3.5,3.5,4.0");
    CHECK(S.stats.tier_compiled == 4 && S.stats.tier_calls == 4);
    CHECK(eval(S, "return two(true, 1)") == "ERR:test:1: attempt to perform arithmetic on a boolean value (local 'a')");
    CHECK(S.stats.tier_compiled == 4 && S.stats.tier_calls == 4 && S.stats.tier_bailouts == 1);   // a fifth combination: no version for it
    CHECK(eval(S, "return two(5, 6)") == "11");
    CHECK(S.stats.tier_calls == 5);
    // `(1 // a) + spin(0)`: the interpreter divides first and raises; the C compiler may evaluate the operands of + in either order,
    // and spin never returns. The generated code must raise (this check would hang otherwise: the alarm ends the test)
    alarm(120);
    eval(S, "local function spin(n) while true do n = n + 1 end return n end function g(a) return (1 // a) + spin(0) end");
    CHECK(eval(S, "return pcall(g, 0)") == "false,test:1: attempt to divide by zero");
    // the same with the arguments of a call, which C compilers often evaluate from the right
    eval(S, "local function spin2(n) while true do n = n + 1 end return n end local function add(x, y) return x + y end "
            "function g2(a) return add(1 // a, spin2(0)) end");
    CHECK(eval(S, "return pcall(g2, 0)") == "false,test:1: attempt to divide by zero");
    alarm(0);
    CHECK(consistent(S));
  }

  std::printf("-- a collector that runs at every safe point\n");
  {
    State S;
    S.open_libs();
    S.gc_stress = true;
    tier_on(S, TierOptions::Sync, 1, cache);
    CHECK(eval(S, "local function f(n) if n < 2 then return n end return f(n - 1) + f(n - 2) end local t = {} for i = 1, 20 do t[i] = f(i) end return t[20], #t") == "6765,20");
    CHECK(S.stats.tier_calls > 0);
    CHECK(consistent(S));
  }

  std::printf("-- the compiled code is cached on disk and found by a second State\n");
  {
    std::string c2 = temp_dir("cache2");
    const char* prog = "local function f(a, b) return (a + b) * (a - b) end return f(7, 3), f(10, 1)";
    {
      State A;
      A.open_libs();
      tier_on(A, TierOptions::Sync, 1, c2);
      CHECK(eval(A, prog) == "40,99");
      CHECK(A.stats.tier_compiles == 1 && A.stats.tier_cache_hits == 0 && A.stats.tier_compiled == 1);
    }
    {
      State B;
      B.open_libs();
      tier_on(B, TierOptions::Sync, 1, c2);
      CHECK(eval(B, prog) == "40,99");
      CHECK(B.stats.tier_compiles == 0 && B.stats.tier_cache_hits == 1 && B.stats.tier_compiled == 1);
      CHECK(B.stats.tier_calls == 2);
    }
  }

  std::printf("-- a compile that fails leaves the interpreter working\n");
  {
    std::string c3 = temp_dir("cache3");
    const char* prog = "local function f(n) if n < 2 then return n end return f(n - 1) + f(n - 2) end return f(15), f(16)";
    {
      State S;  // no such driver
      S.open_libs();
      tier_on(S, TierOptions::Sync, 1, c3, "/nonexistent/dir/nfcxx");
      CHECK(eval(S, prog) == "610,987");
      if (g_il) CHECK(S.stats.tier_failed == 0 && S.stats.tier_compiled == 1 && S.stats.tier_il == 1);  // no driver is needed
      else CHECK(S.stats.tier_failed >= 1 && S.stats.tier_compiled == 0 && S.stats.tier_calls == 0);
      nfcast::Closure* cl = S.load("return 1", "test", nullptr);
      CHECK(cl != nullptr);
      CHECK(consistent(S));
    }
    {
      State S;  // a driver that fails
      S.open_libs();
      tier_on(S, TierOptions::Sync, 1, c3, "/bin/false");
      CHECK(eval(S, prog) == "610,987");
      if (g_il) CHECK(S.stats.tier_failed == 0 && S.stats.tier_compiled == 1);
      else CHECK(S.stats.tier_failed >= 1 && S.stats.tier_compiled == 0);
      CHECK(eval(S, "return f_does_not_exist") == "nil");
    }
    {
      State S;  // a driver that exits 0 and makes nothing
      S.open_libs();
      tier_on(S, TierOptions::Sync, 1, c3, "/bin/true");
      CHECK(eval(S, prog) == "610,987");
      if (g_il) CHECK(S.stats.tier_failed == 0 && S.stats.tier_compiled == 1);
      else CHECK(S.stats.tier_failed >= 1 && S.stats.tier_compiled == 0);
    }
    {
      State S;  // a damaged entry in the cache is replaced
      S.open_libs();
      tier_on(S, TierOptions::Sync, 1, c3);
      CHECK(eval(S, prog) == "610,987");
      CHECK(S.stats.tier_compiled == 1);
      std::string cmd = "for f in '" + c3 + "'/nfcast-tier-*.so; do rm -f \"$f\"; echo damaged > \"$f\"; done";  // new files: S still maps the old ones
      int rc = std::system(cmd.c_str());
      CHECK(rc == 0);
      State T;
      T.open_libs();
      tier_on(T, TierOptions::Sync, 1, c3);
      CHECK(eval(T, prog) == "610,987");
      CHECK(T.stats.tier_compiled == 1 && T.stats.tier_calls >= 1);
    }
  }

  std::printf("-- asynchronous compiles\n");
  {
    State S;
    S.open_libs();
    tier_on(S, TierOptions::Async, 1, cache);
    eval(S, "function afib(n) if n < 2 then return n end return afib(n - 1) + afib(n - 2) end");
    CHECK(eval(S, "return afib(18)") == "2584");              // runs in the interpreter while the compile goes on
    S.tier_wait();
    std::uint64_t calls = S.stats.tier_calls;
    CHECK(S.stats.tier_compiled == 1);
    CHECK(eval(S, "return afib(20)") == "6765");
    CHECK(S.stats.tier_calls == calls + 1);
    CHECK(consistent(S));
    // more compiles than jobs: the others wait their turn, and every function ends up compiled
    {
      State Q;
      Q.open_libs();
      TierOptions o;
      o.mode = TierOptions::Async;
      o.threshold = 1;
      o.jobs = 1;
      o.cache_dir = temp_dir("cache7");
      Q.enable_tier(o);
      CHECK(eval(Q, "local function a(x) return x + 1 end local function b(x) return x * 2 end local function c(x) return x - 3 end return a(1), b(2), c(3)") == "2,4,0");
      Q.tier_wait();
      CHECK(Q.stats.tier_compiled == 3 && Q.stats.tier_failed == 0 && Q.stats.tier_compiles == 3);
      CHECK(eval(Q, "local function a(x) return x + 1 end local function b(x) return x * 2 end local function c(x) return x - 3 end return a(1), b(2), c(3)") == "2,4,0");
    }
    // a State that goes away with a compile still running does not wait for it or leave it behind
    {
      State T;
      T.open_libs();
      tier_on(T, TierOptions::Async, 1, temp_dir("cache4"));
      CHECK(eval(T, "local function g(n) return n * n + 1 end return g(3), g(4)") == "10,17");
    }
  }

  std::printf("-- a host that ignores SIGCHLD\n");
  {
    void (*old)(int) = signal(SIGCHLD, SIG_IGN);   // the compiler's child is reaped by the system: its status is never seen
    State S;
    S.open_libs();
    tier_on(S, TierOptions::Sync, 1, temp_dir("cache5"));
    CHECK(eval(S, "local function f(a, b) return a * b - a end return f(3, 4), f(5, 6)") == "9,25");
    CHECK(S.stats.tier_compiled == 1 && S.stats.tier_calls == 2 && S.stats.tier_failed == 0);
    State T;
    T.open_libs();
    tier_on(T, TierOptions::Async, 1, temp_dir("cache6"));
    CHECK(eval(T, "local function f(a, b) return a * b - a end return f(3, 4), f(5, 6)") == "9,25");
    T.tier_wait();
    CHECK(T.stats.tier_compiled == 1 && T.stats.tier_failed == 0);
    signal(SIGCHLD, old);
  }

  std::printf("-- the exit status of a driver run: seen whatever the host does with SIGCHLD\n");
  {
    for (int ignore = 0; ignore < 2; ++ignore) {
      void (*old)(int) = signal(SIGCHLD, ignore ? SIG_IGN : SIG_DFL);
      const char* codes[] = {"exit 3", "exit 0", "exit 127"};
      const int want[] = {3, 0, 127};
      for (int k = 0; k < 3; ++k) {
        nfceval::build::Child c;
        std::vector<std::string> args = {"/bin/sh", "-c", codes[k]};
        CHECK(nfceval::build::spawn(c, args, "/dev/null"));
        nfceval::build::wait(c, true, 0);
        CHECK(c.finished && c.status == want[k]);
      }
      signal(SIGCHLD, old);
    }
  }

  std::printf("-- on-stack replacement: a loop is taken over in the middle of a call\n");
  {
    std::string oc = temp_dir("cacheosr");
    // The loops of a main chunk or of a function that is called once: compiled when the loop has run 100 iterations, and run to the end
    // as native code. The calls threshold is high so that no whole function is compiled.
    {
      State S;
      S.open_libs();
      tier_osr_on(S, TierOptions::Sync, 100, oc, 1000000);
      CHECK(eval(S, "local s = 0 for i = 1, 10000 do s = s + i % 7 end return s") == "29998");
      CHECK(S.stats.tier_osr_runs == 1 && S.stats.tier_osr_bailouts == 0 && S.stats.tier_calls == 0);
      CHECK(S.stats.tier_compiled == 1);
      CHECK(eval(S, "local x = 1.5 local n = 0 while n < 5000 do x = x * 1.0001 + 0.5 n = n + 1 end return x, n") == eval_plain("local x = 1.5 local n = 0 while n < 5000 do x = x * 1.0001 + 0.5 n = n + 1 end return x, n"));
      CHECK(S.stats.tier_osr_runs == 2);
      CHECK(eval(S, "local k, a = 0, 0 repeat k = k + 1 a = a + k * k until a > 1000000 return k, a") == eval_plain("local k, a = 0, 0 repeat k = k + 1 a = a + k * k until a > 1000000 return k, a"));
      CHECK(S.stats.tier_osr_runs == 3);
      // a main chunk with many locals: the frame of the function the loop is in does not count against the stack the compiled code may use
      {
        std::string many;
        for (int i = 0; i < 150; ++i) many += "local v" + std::to_string(i) + " = " + std::to_string(i) + " ";
        std::uint64_t r0 = S.stats.tier_osr_runs;
        CHECK(eval(S, many + "local s = 0 for i = 1, 1000 do s = s + i % v100 end return s") == eval_plain(many + "local s = 0 for i = 1, 1000 do s = s + i % v100 end return s"));
        CHECK(S.stats.tier_osr_runs == r0 + 1 && S.stats.tier_osr_bailouts == 0);
      }
      // a float loop, a loop that counts down, a return from inside the loop
      CHECK(eval(S, "local t = 0.0 for x = 0.0, 1000.0, 0.5 do t = t + x end return t") == eval_plain("local t = 0.0 for x = 0.0, 1000.0, 0.5 do t = t + x end return t"));
      CHECK(eval(S, "local t = 0 for i = 5000, 1, -3 do t = t + i end return t") == eval_plain("local t = 0 for i = 5000, 1, -3 do t = t + i end return t"));
      CHECK(eval(S, "local function f(m) for d = 2, m do if m % d == 0 then return d end end return m end return f(1000003), f(91)") == "1000003,7");
      CHECK(S.stats.tier_osr_runs == 7);   // f(91) finds its divisor before the loop is hot; f as a whole was compiled by then, for its next call
      CHECK(consistent(S));
    }
    // the locals after the loop, the locals the loop leaves alone, the kind of a number that has both
    {
      State S, P;
      S.open_libs();
      P.open_libs();
      tier_osr_on(S, TierOptions::Sync, 10, oc, 1000000);
      same(P, S, "local keep, name = {1, 2, 3}, 'x' local p, q = 1, 2 for i = 1, 90 do p, q = q, p + q end return p, q, #keep, name", "swap");
      same(P, S, "local e = 0 for i = 1, 100 do e = e + 0.25 end return e, math.type(e)", "either kind");
      same(P, S, "local e = 5 for i = 1, 100 do if i > 200 then e = e + 0.5 end end return e, math.type(e)", "either kind, never a float");
      same(P, S, "local b, c = true, 0 for i = 1, 100 do b = not b if b then c = c + 1 end end return b, c", "a boolean local");
      same(P, S, "local w = 1 for i = 1, 100 do w = w * 3 end return w", "wraparound");
      same(P, S, "local a, b = 1, 2.5 for i = 1, 100 do a, b = b, a end return a, b, math.type(a), math.type(b)", "swapping kinds");
      same(P, S, "local x = 0 for i = math.maxinteger - 40, math.maxinteger do x = x + 1 end return x", "the end of the integers");
      same(P, S, "local x = 0 for i = math.mininteger, math.mininteger + 40 do x = x + 1 end return x", "the start of the integers");
      same(P, S, "local x = 0 for i = 1, 3.7 do x = x + i end for i = 100, 1, -7 do x = x + i end return x", "float limits, negative steps");
      same(P, S, "local x = 0 for i = 1, 100 do for j = i, 100 do x = x + (i ~ j) end end return x", "nested loops");
      same(P, S, "local x = 0.0 for i = 1, 30 do for y = 0.5, 20, 0.25 do x = x + y / i end end return x", "nested float loops");
      same(P, S, "local x, i = 0, 0 while true do i = i + 1 if i > 100 then break end if i % 3 == 0 then gnext = nil end x = x + i end return x, i", "a global write: not a kernel");
      same(P, S, "local t = {} local s = 0 for i = 1, 100 do t[i] = i end for i = 1, #t do s = s + t[i] end return s", "tables");
      same(P, S, "local s = 0 for i = 1, 100 do s = s + math.floor(i / 3) end return s", "a native function");
      same(P, S, "local s = 0 for i = 1, 100 do local f = function() return i end s = s + f() end return s", "a closure");
      same(P, S, "local function sq(x) return x * x end local s = 0 for i = 1, 100 do s = s + sq(i) end return s", "a kernel called from the loop");
      same(P, S, "local s = 0 for i = 1, 100 do s = s + undefinedfn(i) end return s", "an error: calling nil");
      same(P, S, "local s = 'a' for i = 1, 100 do s = s + 1 end return s", "an error: arithmetic on a string");
      CHECK(S.stats.tier_osr_runs >= 10);
      CHECK(consistent(S) && consistent(P));
    }
    // a loop that fails half way: the interpreter goes on from where compiled code took over, and finds the error
    {
      State S, P;
      S.open_libs();
      P.open_libs();
      tier_osr_on(S, TierOptions::Sync, 10, oc, 1000000);
      const char* prog = "local function f(d) local acc = 0 for i = 1, 1000 do acc = acc + 1000 // (d - i) end return acc end return pcall(f, 500)";
      same(P, S, prog, "an integer division by zero half way");
      CHECK(S.stats.tier_osr_runs == 0 && S.stats.tier_osr_bailouts == 1);
      same(P, S, "local function f(d) local acc = 0 for i = 1, 1000 do acc = acc + 1000 // (d - i) end return acc end return f(2000)", "the same loop without the error");
      CHECK(S.stats.tier_osr_runs == 1);
      same(P, S, "local x, i = 0, 0 while i < 100 do i = i + 1 x = x + (i & 1.5) end return x", "a bitwise operation on a float");
      same(P, S, "local x, i = 0, 0 while i < 100 do i = i + 1 x = x | (i * 0.5) end return x", "a bitwise operation on a float (either kind)");
      same(P, S, "local x, y = 0, 3 for i = 1, 100 do x = x + i % (y - i) end return x", "a modulo by zero");
      same(P, S, "local x = 0 local function g(n) return g(n + 1) + 1 end for i = 1, 100 do x = x + i if i == 50 then x = x + g(1) end end return x", "a runaway recursion");
      same(P, S, "local function g(n) if n == 0 then return 0 end return g(n - 1) + 1 end local x = 0 for i = 1, 100 do x = x + g(i * 100) end return x", "a deep recursion");
      CHECK(consistent(S) && consistent(P));
    }
    // a loop that is abandoned is not tried at every iteration; one that keeps being abandoned is given up
    {
      State S;
      S.open_libs();
      tier_osr_on(S, TierOptions::Sync, 10, oc, 1000000);
      CHECK(eval(S, "local function f(d) local acc = 0 for i = 1, 100000 do acc = acc + 1000 // (d - i) end return acc end return pcall(f, 99990)") ==
            "false,test:1: attempt to divide by zero");
      CHECK(S.stats.tier_osr_bailouts == 1);
      CHECK(eval(S, "local function f(d) local acc = 0 for i = 1, 100 do acc = acc + 1000 // (d - i) end return acc end "
                    "local n = 0 for k = 1, 40 do if not pcall(f, 50) then n = n + 1 end end return n") == "40");
      CHECK(S.stats.tier_osr_bailouts <= 12);   // 8 abandoned runs, then the loop is left to the interpreter
      // a guard that keeps failing (one cell assigned and reached in two ways) is given up in the same way
      std::uint64_t b0 = S.stats.tier_osr_bailouts;
      const char* alias = "local c = 0 local function inc() c = c + 1 end local function f() for i = 1, 50 do c = c + 2 inc() end return c end "
                          "local t = 0 for k = 1, 40 do t = t + f() end return t, c";
      CHECK(eval(S, alias) == eval_plain(alias));
      CHECK(S.stats.tier_osr_bailouts - b0 <= 12 && S.stats.tier_osr_bailouts > b0);
      CHECK(consistent(S));
    }
    // other types of the locals: another version; a binding that changed; the option that turns it off
    {
      State S, P;
      S.open_libs();
      P.open_libs();
      tier_osr_on(S, TierOptions::Sync, 5, oc, 1000000);
      const char* prog = "local function total(a, b) local r = a for i = 1, 50 do r = r + b end return r end return total(0, 1), total(0, 1.5), total(0.5, 1), total(1, 1), total(1, 2)";
      same(P, S, prog, "four kinds of arguments");
      CHECK(S.stats.tier_osr_runs >= 3);   // the other calls ran in the version of the whole function that the loop's iterations made
      same(P, S, "scale = 2 local function ld(n) local s = 0 for i = 1, n do s = s + i * scale end return s end local a = ld(100) scale = 2.5 local b = ld(100) scale = 'x' return a, b, pcall(ld, 100)", "a global that changes type");
      same(P, S, "local function k(x) return x + 1 end function kg(x) return k(x) end local s = 0 for i = 1, 100 do s = s + kg(i) end kg = function(x) return x * 2 end for i = 1, 100 do s = s + kg(i) end return s", "a callee that is rebound");
      CHECK(S.tier_loops(Value()) == "not a script function");
      CHECK(consistent(S));
    }
    {
      State S;
      S.open_libs();
      tier_osr_on(S, TierOptions::Sync, 10, oc, 1000000);
      TierOptions o;
      o.mode = TierOptions::Sync;
      o.threshold = o.loop_threshold = 10;
      o.cache_dir = oc;
      o.osr = false;
      S.enable_tier(o);
      CHECK(eval(S, "local s = 0 for i = 1, 1000 do s = s + i end return s") == "500500");
      CHECK(S.stats.tier_osr_runs == 0 && S.stats.tier_compiled == 0);
    }
    // a loop entered again after its compile (a function called twice): taken over at the entry, not in the middle. The function is not a
    // kernel as a whole (a table), so only its loop is compiled.
    {
      State S;
      S.open_libs();
      tier_osr_on(S, TierOptions::Sync, 50, oc, 100000);
      eval(S, "function two(n) local t = {} local s = 0 for i = 1, n do s = s + i end t[1] = s return t[1] end");
      CHECK(eval(S, "return two(1000)") == "500500");
      CHECK(S.stats.tier_osr_runs == 1 && S.stats.tier_osr_bailouts == 0);
      CHECK(eval(S, "return two(10)") == "55");                  // 10 iterations: never reaches the threshold again, but the loop is compiled
      CHECK(S.stats.tier_osr_runs == 2 && S.stats.tier_calls == 0);
      CHECK(eval(S, "return two(0), two(1)") == "0,1");          // a loop that does not run, a loop with one iteration
      CHECK(S.stats.tier_osr_runs == 3);
      nfcast::Closure* cl = S.load("return two", "test", nullptr);
      Rets o2;
      S.call(Value::function(cl), nullptr, 0, o2);
      CHECK(S.tier_loops(o2.p[0]).find("compiled i") != std::string::npos);
      CHECK(S.tier_state(o2.p[0]).find("compiled") == std::string::npos);   // the function as a whole was not compiled
      CHECK(S.tier_loops(o2.p[0]).find("line 1") == 0);
    }
    // the collector at every safe point
    {
      State S, P;
      S.open_libs();
      P.open_libs();
      S.gc_stress = true;
      tier_osr_on(S, TierOptions::Sync, 3, oc);
      same(P, S, "local t = {} local s = 0 for i = 1, 200 do s = s + i % 5 end for i = 1, 50 do t[i] = {i} end local u = 0 for i = 1, 50 do u = u + t[i][1] end return s, u", "collector stress");
      CHECK(S.stats.tier_osr_runs >= 1);
      CHECK(consistent(S));
    }
    // compiling in the background: the loop is taken over once the code is there
    {
      State S, P;
      S.open_libs();
      P.open_libs();
      tier_osr_on(S, TierOptions::Async, 10, temp_dir("cacheosr2"));
      for (int k = 0; k < 3; ++k) same(P, S, "local s = 0 for i = 1, 3000 do s = s + i % 7 end return s", "async");
      S.tier_wait();
      same(P, S, "local s = 0 for i = 1, 3000 do s = s + i % 7 end return s", "async, after the compile");
      CHECK(S.stats.tier_compiled >= 1 && S.stats.tier_failed == 0);   // three chunks with the same loop were being built at once
    }
    // a parse-level corner: a vararg main chunk with a loop that reads `...`: not a kernel
    {
      State S, P;
      S.open_libs();
      P.open_libs();
      tier_osr_on(S, TierOptions::Sync, 3, oc);
      same(P, S, "local s = 0 for i = 1, 100 do s = s + select('#', ...) end return s", "varargs in the loop");
    }
  }

  std::printf("-- kernels that assign upvalues; loops over locals that closures capture and over callees that are locals\n");
  {
    std::string oc = temp_dir("cacheup");
    // A function that assigns an upvalue is a kernel now: the assignment is made when the call has ended.
    {
      State S, P;
      S.open_libs();
      P.open_libs();
      tier_on(S, TierOptions::Sync, 1, oc);
      same(P, S, "local n = 0 local function inc(x) n = n + x return n end local r = 0 for i = 1, 20 do r = r + inc(i) end return r, n", "an upvalue assigned");
      CHECK(S.stats.tier_calls > 0);
      same(P, S, "local n = 0 local function inc(x) n = n + x end for i = 1, 10 do inc(0.5) end return n, math.type(n)", "an upvalue that takes both kinds");
      same(P, S, "local a, b = 1, 2 local function sw() a, b = b, a + b end for i = 1, 20 do sw() end return a, b", "multiple assignment to upvalues");
      same(P, S, "local n = 0 local function f(x) n = n + 1 return 10 // (3 - x) end local ok, e = pcall(function() for i = 1, 6 do f(i) end end) return ok, e, n", "an error after assignments");
      same(P, S, "local n = 0 local function f(x) n = n + 1 if x == 0 then return 0 end return f(x - 1) + 1 end return f(30), n", "a recursion that assigns");
      same(P, S, "local n = 0 local function f(x) n = n + 1 return f(x + 1) + 1 end local ok, e = pcall(f, 1) return ok, e, n > 100", "a runaway recursion that assigns");
      same(P, S, "local t = true local function f(x) t = not t return x end for i = 1, 5 do f(i) end return t", "a boolean upvalue");
      same(P, S, "local t = 1 local function f(x) t = x > 2 return x end for i = 1, 5 do f(i) end return t", "an upvalue that is an integer, then a boolean");
      same(P, S, "local c = 0 local function w() c = c + 1 end local function r() return c end local x = 0 for i = 1, 20 do w() x = x + r() end return x, c", "an assigned cell reached by two functions");
      same(P, S, "local function mk() local c = 0 return function() c = c + 1 end, function() return c end end local i1, g1 = mk() local i2, g2 = mk() "
                 "for i = 1, 20 do i1() i2() i2() end return g1(), g2()", "two counters");
      same(P, S, "g = 0 local function f() g = g + 1 end for i = 1, 5 do f() end return g", "a global is not assigned by a kernel");
      CHECK(S.stats.tier_aborts >= 1);
      CHECK(consistent(S) && consistent(P));
    }
    // loops: a local captured by a closure is handed over as a cell, and a callee may be a local of the running function
    {
      State S, P;
      S.open_libs();
      P.open_libs();
      tier_osr_on(S, TierOptions::Sync, 3, oc, 1000000);
      std::uint64_t r0, b0;
      same(P, S, "local c = 0 local function get() return c end for i = 1, 100 do c = c + i end return c, get()", "a captured local");
      CHECK(S.stats.tier_osr_runs == 1);
      CHECK(S.stats.tier_osr_runs == 1 && S.stats.tier_osr_bailouts == 0);   // through the cell
      same(P, S, "local c = 0.5 local function get() return c end for i = 1, 10 do c = c * 2 end return c, get(), math.type(c)", "a captured float");
      same(P, S, "local c = 1 local function get() return c end for i = 1, 10 do c = c + 0.5 end return c, get(), math.type(get())", "a captured number of both kinds");
      r0 = S.stats.tier_osr_runs;
      same(P, S, "local c = 0 local function inc() c = c + 1 end for i = 1, 100 do c = c + 10 inc() end return c", "a captured local and a function that assigns it");
      CHECK(S.stats.tier_osr_runs == r0);   // one cell reached in two ways while it is assigned: the guard fails, the interpreter runs the loop
      same(P, S, "local c = 0 local function get() return c end local s = 0 for i = 1, 100 do c = c + 1 s = s + get() end return s, c", "a captured local and a function that reads it");
      same(P, S, "local function sq(x) return x * x end local s = 0 for i = 1, 100 do s = s + sq(i) end return s", "a local function called by the loop");
      CHECK(S.stats.tier_osr_runs >= 4);
      r0 = S.stats.tier_osr_runs;
      b0 = S.stats.tier_osr_bailouts;
      same(P, S, "local function sq(x) return x * x end local s = 0 for i = 1, 100 do s = s + sq(i) end return s", "a local function called by the loop, again");
      CHECK(S.stats.tier_osr_runs == r0 + 1 && S.stats.tier_osr_bailouts == b0);   // the callee is found in the frame, and the loop runs as native code
      r0 = S.stats.tier_osr_runs;
      same(P, S, "local function fact(n) if n < 2 then return 1 end return n * fact(n - 1) end local s = 0 for i = 1, 25 do s = s + fact(i) % 1000 end return s", "a recursive local function (a cell)");
      CHECK(S.stats.tier_osr_runs == r0 + 1);   // a callee in a Cell is found too
      same(P, S, "local f = function(x) return x + 1 end local s = 0 for i = 1, 20 do s = s + f(i) end f = function(x) return x * 2 end for i = 1, 20 do s = s + f(i) end return s", "the local is another function the next time");
      same(P, S, "local f = function(x) return x + 1 end local s = 0 for i = 1, 20 do if i == 10 then f = function(x) return x * 2 end end s = s + f(i) end return s", "the local is assigned in the loop");
      r0 = S.stats.tier_osr_runs;
      same(P, S, "local G local function mk() local c = 0 G = function() return c end for i = 1, 100 do c = c + i if c > 1000 then return c end end return -1 end "
                 "local r = mk() return r, G()", "a return from a loop: the cell a closure holds is written first");
      CHECK(S.stats.tier_osr_runs == r0 + 1);
      same(P, S, "local f = 5 local s = 0 for i = 1, 20 do s = s + f(i) end return s", "a local that is not a function");
      same(P, S, "local f = math.abs local s = 0 for i = 1, 30 do s = s + f(-i) end return s", "a native function in a local");
      CHECK(consistent(S) && consistent(P));
    }
  }

  std::printf("-- Merkle hashes of the lowered form, and versions with one hash sharing a shared object (docs/notes/astro.md, \"lib/ast spike\")\n");
  {
    // The function a chunk returns.
    auto fn = [](State& S, const std::string& code) {
      std::string err;
      nfcast::Closure* ch = S.load(code, "test", &err);
      Rets out;
      S.call(Value::function(ch), nullptr, 0, out);
      return out.p[0];
    };
    State H;
    H.open_libs();
    tier_on(H, TierOptions::Sync, 1000000, temp_dir("mhash"));  // never hot: only the hashes are asked for
    Value ai[2] = {Value::integer(7), Value::integer(3)};
    Value af[2] = {Value::number(7.5), Value::number(3.0)};
    std::vector<std::uint64_t> a = H.tier_merkle(fn(H, "return function(a, b) return (a + b) * (a - b) end"), ai, 2);
    // other local names, other lines, a function in the middle of a bigger chunk: the same hash
    std::vector<std::uint64_t> b = H.tier_merkle(fn(H, "local z = 1\n\n\nreturn function(x, y)\n  return (x + y) * (x - y)\nend"), ai, 2);
    std::vector<std::uint64_t> c = H.tier_merkle(fn(H, "return function(a, b) return (a + b) * (a + b) end"), ai, 2);    // a different operator
    std::vector<std::uint64_t> d = H.tier_merkle(fn(H, "return function(a, b) return (a + b) * (a - b + 0) end"), ai, 2); // a different tree
    std::vector<std::uint64_t> e = H.tier_merkle(fn(H, "return function(a, b) return (a + b) * (a - b) end"), af, 2);     // other argument types
    CHECK(!a.empty() && a.size() > 5);
    CHECK(a == b);
    CHECK(!c.empty() && c[0] != a[0]);
    CHECK(!d.empty() && d[0] != a[0] && d[0] != c[0]);
    CHECK(!e.empty() && e[0] != a[0]);
    int common = 0;  // the subtree (a + b) is in both: below the root, equal hashes exist, and so do different ones
    for (std::size_t i = 1; i < a.size(); ++i) {
      bool in_c = false;
      for (std::size_t j = 1; j < c.size(); ++j) in_c = in_c || a[i] == c[j];
      common += in_c;
    }
    CHECK(common > 0 && common < static_cast<int>(a.size() - 1));

    // three functions with the same hash and one with another; results with sharing off, on and checked, and in the interpreter
    const char* prog =
        "local function f(a, b) return (a + b) * (a - b) end\n"
        "local function g(x, y)\n  return (x + y) * (x - y)\nend\n"
        "local h = function(p, q) return (p + q) * (p - q) end\n"
        "local function k(a, b) return (a + b) * (a - b) + 1 end\n"
        "return f(7, 3), g(10, 1), h(5, 5), k(7, 3), f(2, 9), g(4, 4)";
    std::string want = eval_plain(prog);
    CHECK(want == "40,99,0,41,-77,0");
    for (unsigned share = 0; share <= 2; ++share) {
      State S;
      S.open_libs();
      TierOptions o;
      o.mode = TierOptions::Sync;
      o.threshold = o.loop_threshold = 1;
      o.osr = false;
      o.cache_dir = temp_dir("share");
      o.share = share;
      S.enable_tier(o);
      CHECK(eval(S, prog) == want);
      CHECK(S.stats.tier_compiled == 4 && S.stats.tier_failed == 0);
      CHECK(S.stats.tier_compiles == 2);  // f, g and h are one object, k another (the disk cache alone finds this too: their source text is equal)
      CHECK(S.stats.tier_share_hits == (share == 1 && !g_il ? 2u : 0u));
      CHECK(S.stats.tier_share_conflicts == 0);
      CHECK(consistent(S));
    }
  }

  std::printf("-- natives with a tier signature: called from compiled code, each call made once\n");
  for (int stress = 0; stress < 2; ++stress) {
    State S;
    S.open_libs();
    S.gc_stress = stress != 0;
    S.inlining = false;  // a small kernel inlined at its call site is not entered through the tier, and these checks count the tier's calls
    reg_natives(S);
    tier_on(S, TierOptions::Sync, 1, cache);
    same_calls(S, "function k(x) return bump(x) * 2 + 1 end local s = 0 for i = 1, 50 do s = s + k(i) end return s, bump(0)",
               "a native in a kernel");
    CHECK(S.stats.tier_native_calls >= 50 && S.stats.tier_calls >= 50 && S.stats.tier_aborts == 0);
    // abandoned after the native ran: the interpreter redoes the call and gets the native's result again instead of calling it
    std::uint64_t aborts = S.stats.tier_aborts, replays = S.stats.tier_replays;
    same_calls(S, "function k2(x, d) local a = bump(x) return a // d end for i = 1, 5 do k2(i, 1) end return pcall(k2, 7, 0)",
               "a division by zero after a native call");
    CHECK(S.stats.tier_aborts == aborts + 1 && S.stats.tier_replays == replays + 1);
    // the native raises: the run is abandoned, and the redo raises the same error where the call is
    replays = S.stats.tier_replays;
    same_calls(S, "function k3(x) return boom(x) + 1 end for i = 1, 5 do k3(i) end return pcall(k3, -1)", "an error raised by a native");
    CHECK(S.stats.tier_replays == replays + 1);
    // a result that is not what the signature says: abandoned, and the interpreter goes on with the value the native returned
    aborts = S.stats.tier_aborts;
    same_calls(S, "function k4(x) return liar(x) + 1 end local t = {} for i = 1, 6 do t[#t + 1] = tostring(k4(i)) end return table.concat(t, ',')",
               "a result of another type than the signature's");
    CHECK(S.stats.tier_aborts >= aborts + 3);
    // natives called in a loop, then an error half way: the calls before it are not made again
    same_calls(S, "function k5(n) local s = 0 for i = 1, n do s = s + bump(1) // (i - 5) end return s end k5(3) return pcall(k5, 10)",
               "native calls in a loop before an error");
    // a native without a result, as a statement
    same_calls(S, "function k6(x) note(x) note(x + 1) return x end local s = 0 for i = 1, 10 do s = s + k6(i) end return s", "a native as a statement");
    // a native that runs compiled code (which calls natives of its own), in a run that is then abandoned
    same_calls(S, "function inner(x) return bump(x) end function outer(x, d) return cb(x) // d end for i = 1, 4 do outer(i, 1) end return pcall(outer, 5, 0)",
               "a native that calls compiled code, then an abandoned run");
    CHECK(consistent(S));
  }
  {
    State S;
    S.open_libs();
    reg_natives(S);
    tier_on(S, TierOptions::Sync, 1, cache);
    // an argument of another type than the signature names: not a kernel
    g_calls = 0;
    CHECK(eval(S, "function k7(x) return bump(x) end return k7(1.5), k7(2.5)") == "1,3");
    nfcast::Closure* cl = S.load("return k7", "test", nullptr);
    Rets o;
    S.call(Value::function(cl), nullptr, 0, o);
    CHECK(S.tier_state(o.first()).find("tier signature wants") != std::string::npos);
    CHECK(S.stats.tier_native_calls == 0);
    // the binding of the native changes: the guard fails and the interpreter calls what it holds now
    g_calls = 0;
    CHECK(eval(S, "function k9(x) return bump(x) + 0 end return k9(1), k9(2)") == "1,3");
    std::uint64_t misses = S.stats.tier_guard_misses;
    CHECK(eval(S, "bump = function(x) return -x end return k9(3)") == "-3");
    CHECK(S.stats.tier_guard_misses == misses + 1);
    CHECK(consistent(S));
  }

  // State::bind_globals (docs/notes/luajit.md, "Early binding"): `math.pi`, `math.huge` and the bound `math.sqrt` / `math.abs` are
  // constants, so a kernel that uses them compiles; without the binding a kernel that reads `math.pi` is refused (a field read as a
  // value), and one that only calls `math.abs` compiles once its field nodes have settled (the section on the math functions).
  std::printf("-- library fields bound at load\n");
  {
    const char* code =
        "local function dist(x, y) if x > math.huge then return 0.0 end return math.sqrt(x * x + y * y) * math.pi end\n"
        "local function l1(a, b) return math.abs(a) + math.abs(b) end\n"
        "local s, t = 0.0, 0\n"
        "for i = -300, 300 do s = s + dist(i, i + 1) t = t + l1(i, -i) + l1(math.mininteger, 0) end\n"
        "return s, t, l1(-2.5, 1), dist(3, 4)";
    State plain;
    plain.open_libs();
    std::string want = eval(plain, code);
    State S;
    S.open_libs();
    S.bind_globals = true;
    tier_on(S, TierOptions::Sync, 1, cache);
    CHECK(eval(S, code) == want);
    CHECK(S.stats.tier_compiled >= 2 && S.stats.tier_failed == 0 && S.stats.tier_bailouts == 0);
    State U;
    U.open_libs();
    tier_on(U, TierOptions::Sync, 1, cache);
    CHECK(eval(U, code) == want);
    {
      nfcast::Closure* cl = U.load("local function dist(x, y) return math.sqrt(x * x + y * y) * math.pi end for i = 1, 20 do dist(i, 1) end return dist", "test", nullptr);
      Rets o;
      U.call(Value::function(cl), nullptr, 0, o);
      CHECK(U.tier_state(o.first()).find("ineligible") != std::string::npos);
    }
    CHECK(consistent(S));
  }

  // The math library functions the tier runs as operations (docs/notes/ast.md, "Native calls"): floor, ceil, min, max, fmod, abs,
  // sqrt, tointeger, ult and the libm functions, as fields bound at load, as fields read at every call, and through upvalues and
  // globals that hold them. The results are the interpreter's, the kinds included.
  std::printf("-- math library functions as operations\n");
  {
    auto fn_state = [](State& S, const char* name) {
      nfcast::Closure* cl = S.load(std::string("return ") + name, "test", nullptr);
      Rets o;
      S.call(Value::function(cl), nullptr, 0, o);
      return S.tier_state(o.first());
    };
    const char* defs =
        "function quant(x) return math.floor(x) * 3 + math.ceil(x) end\n"
        "function clamp(x, lo, hi) return math.min(math.max(x, lo), hi) end\n"
        "function rem(a, b) return math.fmod(a, b) end\n"
        "function toint(x) return math.tointeger(x) end\n"
        "function below(a, b) if math.ult(a, b) then return 1 end return 0 end\n"
        "function wave(x) return math.sin(x) + math.cos(x) * math.tan(x) + math.asin(x) - math.acos(x) + math.atan(x) + math.atan(x, 3) end\n"
        "function grow(x) return math.log(math.exp(x) + math.sqrt(x)) + math.abs(-x) end\n"
        "function span(a, b, c) return math.max(a, b, c) - math.min(a, b, c) end\n";
    const char* use =
        "local t = {}\n"
        "for i = -40, 40 do\n"
        "  local x = i * 0.37\n"
        "  t[#t + 1] = quant(i) + quant(x) + clamp(i, -5, 5) + rem(i * 7, 5) + rem(i, -1) + toint(i * 2.0) + toint(i) + below(i, 3)\n"
        "  t[#t + 1] = clamp(x, -1.5, 2.25) + rem(x, 2.5) + rem(i, 0.75) + wave(x * 0.02) + grow(x * x) + span(x, 1.5, -x) + span(i, 3, -i)\n"
        "end\n"
        "local nan, z = 0.0 / 0.0, 0.0\n"
        "return table.concat(t, ' '), clamp(nan, 1.0, 2.0), clamp(1.0, nan, 2.0) ~= clamp(1.0, nan, 2.0), 1 / clamp(z, -z, z), 1 / clamp(-z, z, z),\n"
        "  clamp(3, 1, 2.5), clamp(2, 1, 2.5), clamp(2.0, 1, 3), clamp(1, 1.0, 3), span(1, 2.0, 3), span(1.5, 1, 1), quant(-0.0), rem(-6, 4), rem(6, -4),\n"
        "  rem(math.mininteger, -1), rem(5.5, 0.0) ~= rem(5.5, 0.0), toint(2.0 ^ 53), quant(2.0 ^ 62), below(-1, 1), below(1, -1)";
    State plain;
    plain.open_libs();
    plain.bind_globals = true;
    eval(plain, defs);
    std::string want = eval(plain, use);
    // bound at load: every function is a kernel at its first call
    State S;
    S.open_libs();
    S.bind_globals = true;
    tier_on(S, TierOptions::Sync, 1, cache);
    eval(S, defs);
    std::string got = eval(S, use);
    CHECK(got == want);
    if (got != want) std::printf("  got  %s\n  want %s\n", got.c_str(), want.c_str());
    CHECK(S.stats.tier_compiled >= 12 && S.stats.tier_failed == 0 && S.stats.tier_ineligible == 0 && S.stats.tier_aborts == 0);
    CHECK(fn_state(S, "quant").find("compiled i->i") != std::string::npos && fn_state(S, "quant").find("compiled f->i") != std::string::npos);
    CHECK(fn_state(S, "clamp").find("compiled iif->n") != std::string::npos);   // an integer or a float, as the values fall
    CHECK(fn_state(S, "clamp").find("compiled iii->i") != std::string::npos && fn_state(S, "clamp").find("compiled fff->f") != std::string::npos);
    CHECK(fn_state(S, "rem").find("compiled ii->i") != std::string::npos && fn_state(S, "rem").find("compiled ff->f") != std::string::npos);
    CHECK(fn_state(S, "below").find("compiled ii->i") != std::string::npos);
    // the values the code is abandoned on: the interpreter gives the float, the nil and the error
    std::uint64_t aborts = S.stats.tier_aborts;
    same(plain, S, "return quant(1e300), quant(-1e300), math.type(quant(2.0 ^ 63)), quant(0.0 / 0.0) ~= quant(0.0 / 0.0), toint(2.5), toint(1e300)", "floor of a float beyond the integers");
    CHECK(S.stats.tier_aborts >= aborts + 6);
    same(plain, S, "return pcall(rem, 1, 0)", "fmod of integers by zero");
    same(plain, S, "return pcall(quant, 'x'), pcall(clamp, 1, 2, {}), quant('2.5')", "other arguments");
    CHECK(consistent(S));

    // read at every call (the field nodes have settled by the third call), and through upvalues and globals
    const char* defs2 =
        "local floor, max = math.floor, math.max\n"
        "gmin, gsin = math.min, math.sin\n"
        "function f_up(x) return floor(x) + max(x, 2) end\n"
        "function f_glob(x) return gmin(x, 2.5) + gsin(x) end\n"
        "function f_field(x) return math.floor(x) + math.ceil(x) * math.max(x, 1) end\n";
    const char* use2 = "local s = 0 for i = 1, 40 do s = s + f_up(i * 0.5) + f_glob(i * 0.25) + f_field(i * 0.75) end return s";
    State plain2;
    plain2.open_libs();
    eval(plain2, defs2);
    std::string want2 = eval(plain2, use2);
    State U;
    U.open_libs();
    tier_on(U, TierOptions::Sync, 3, cache);
    eval(U, defs2);
    CHECK(eval(U, use2) == want2);
    CHECK(U.stats.tier_compiled == 3 && U.stats.tier_failed == 0 && U.stats.tier_calls >= 3 && U.stats.tier_bailouts == 0);  // (the later calls are inlined)
    CHECK(fn_state(U, "f_field").find("compiled f->n") != std::string::npos);
    // a binding that holds another function is a guard that fails: the interpreter calls what it holds
    std::uint64_t misses = U.stats.tier_guard_misses;
    same(plain2, U, "gmin = math.max return f_glob(1.5)", "a global that holds another math function");
    same(plain2, U, "gmin = function(a, b) return 100.0 end return f_glob(1.5)", "a global that holds a script function");
    same(plain2, U, "local saved = math.floor math.floor = math.ceil local r = f_field(1.5) math.floor = saved return r, f_field(1.5)", "a field that is replaced");
    same(plain2, U, "local m = math math = {floor = function() return 7 end, ceil = m.ceil, max = m.max} local r = f_field(1.5) math = m return r, f_field(1.5)", "the table that is replaced");
    CHECK(U.stats.tier_guard_misses >= misses + 4);
    CHECK(consistent(U));

    // what is not lowered
    State R;
    R.open_libs();
    R.bind_globals = true;
    tier_on(R, TierOptions::Sync, 1, cache);
    CHECK(eval(R, "function r1(a, b) local x = a if b then x = 2.5 end return math.fmod(x, 2) end return r1(5, false), r1(5, true)") == "1,0.5");
    CHECK(fn_state(R, "r1").find("math.fmod of a number that is an integer or a float only at run time") != std::string::npos);
    CHECK(eval(R, "function r2(a) return math.floor(a > 1) end return pcall(r2, 2)").find("false") == 0);
    CHECK(fn_state(R, "r2").find("not a number") != std::string::npos);
    CHECK(eval(R, "function r3(a) return math.log(a, 2) end return r3(8)") == "3.0");
    CHECK(fn_state(R, "r3").find("number of arguments") != std::string::npos);
    CHECK(eval(R, "function r4(a) return math.random(a, a) end return r4(3)") == "3");
    CHECK(fn_state(R, "r4").find("a library function the tier does not lower") != std::string::npos);
    CHECK(R.stats.tier_compiled == 0);

    // The depth limit: a math function is a native call in the interpreter, which raises a stack overflow when the function that
    // makes it runs at State::max_depth; the compiled code leaves that to the interpreter.
    const char* deep =
        "local floor = math.floor\n"
        "local function deep(n) if n > 0 then return deep(n - 1) + 0 end return floor(2.5) end\n"
        "local r = ''\n"
        "for k = 90, 100 do local ok, v = pcall(deep, k) r = r .. (ok and 'y' or 'n') end\n"
        "return r";
    State dp;
    dp.open_libs();
    dp.max_depth = 100;
    std::string dwant = eval(dp, deep);
    State D;
    D.open_libs();
    D.max_depth = 100;
    tier_on(D, TierOptions::Sync, 1, cache);
    std::string dgot = eval(D, deep);
    CHECK(dgot == dwant && dwant.find("yn") != std::string::npos);
    if (dgot != dwant) std::printf("  depth: got %s, want %s\n", dgot.c_str(), dwant.c_str());
    CHECK(D.stats.tier_compiled >= 1 && D.stats.tier_calls >= 1);

    // loops of a chunk (on-stack replacement), through locals of the running function
    const char* loop =
        "local floor, min, max, fmod, sin = math.floor, math.min, math.max, math.fmod, math.sin\n"
        "local a, b = 0, 0.0\n"
        "for i = 1, 400 do a = a + min(floor(i * 0.3), 90) + max(i % 9, 4) + fmod(i, 7) b = b + sin(i * 0.5) + max(0.25, i * 0.001) end\n"
        "local n1, n2 = 0, 0\n"
        "for i = 1, 300 do local x = i * 1.5 if i % 50 == 0 then x = x * 1e18 end local v = floor(x) if v % 2 == 0 then n1 = n1 + 1 else n2 = n2 + 1 end end\n"
        "return a, b, n1, n2";
    State O;
    O.open_libs();
    tier_osr_on(O, TierOptions::Sync, 10, cache);
    CHECK(eval(O, loop) == eval_plain(loop));
    CHECK(O.stats.tier_compiled >= 1 && O.stats.tier_osr_runs >= 1 && O.stats.tier_failed == 0);
    CHECK(O.stats.tier_osr_bailouts >= 1);  // the second loop: the float beyond the integers abandons the run, the interpreter goes on
    CHECK(consistent(O));
  }

  // The 3.0 syntax the tier lowers (docs/notes/luajit.md, "The tiers"): `??` (a kernel's value is never nil, so it is its left
  // operand; a call that returns nothing is nil), the hidden slot of a compound assignment as a declaration, and in a loop that is
  // taken over the count and the constant-key reads of a named vararg, which are values of the frame checked at entry.
  std::printf("-- the 3.0 syntax: ??, hidden slots, named varargs\n");
  {
    const char* defs =
        "calls = 0\n"
        "function side(x) calls = calls + 1 return x end\n"
        "function co(x, d) return (x ?? d) + 1 end\n"
        "function co2(x) return x ?? side(7) end\n"
        "function nothing() end\n"
        "function covoid(d) return (nothing() ?? d) * 2 end\n"
        "function cob(x, y) if (x > y) ?? false then return 1 end return 0 end\n";
    const char* use = "return co(1, 2), co(1.5, 2), co(0, 2.5), co2(3), co2(-0.0), covoid(4), covoid(1.5), cob(2, 1), cob(1, 2), calls";
    State plain;
    plain.open_libs();
    eval(plain, defs);
    std::string want = eval(plain, use);
    State S;
    S.open_libs();
    tier_on(S, TierOptions::Sync, 1, cache);
    eval(S, defs);
    CHECK(eval(S, use) == want);
    CHECK(want == "2,2.5,1,3,-0.0,8,3.0,1,0,0");
    CHECK(S.stats.tier_compiled >= 7 && S.stats.tier_failed == 0 && S.stats.tier_ineligible == 0);
    {  // co2's right operand calls side, which is not a kernel (it assigns a global): it is never evaluated, and not lowered
      nfcast::Closure* cl = S.load("return co2", "test", nullptr);
      Rets o;
      S.call(Value::function(cl), nullptr, 0, o);
      CHECK(S.tier_state(o.first()).find("compiled i->i") != std::string::npos);
    }
    same(plain, S, "return pcall(co, false, 2), pcall(co, nil, 2), co(nil, 2.5), pcall(co, nil, nil)", "?? of values that are not numbers");
    CHECK(consistent(S));

    // a named vararg in a loop that is taken over: the count and a constant key; another kind of value at the next call is a guard
    const char* va =
        "local function scale(k, ...w)\n"
        "  local s = 0\n"
        "  for i = 1, k do s = s + w[1] * i + w.n end\n"
        "  return s\n"
        "end\n"
        "local function first(k, ...w)\n"
        "  local s = 0\n"
        "  for i = 1, k do s = s + (w[1] ?? 0) + w[i % 2 + 1] end\n"   // a key that is not a constant: not this tier's
        "  return s\n"
        "end\n"
        "return scale(200, 3, 4), scale(200, 0.5), scale(200, 3, 4, 5), pcall(scale, 200), pcall(scale, 20, 'a'), first(100, 1, 2)";
    State V;
    V.open_libs();
    tier_osr_on(V, TierOptions::Sync, 10, cache, 1000000);
    CHECK(eval(V, va) == eval_plain(va));
    // (the kind of a vararg is an entry guard, not part of the loop's signature: the call with a float is interpreted)
    CHECK(V.stats.tier_compiled >= 1 && V.stats.tier_osr_runs >= 2 && V.stats.tier_osr_bailouts >= 1 && V.stats.tier_failed == 0);
    CHECK(V.stats.tier_osr_ineligible >= 1);
    {
      nfcast::Closure* cl = V.load("local function first(k, ...w) local s = 0 for i = 1, k do s = s + w[i % 2 + 1] end return s end first(100, 1, 2) return first", "test", nullptr);
      Rets o;
      V.call(Value::function(cl), nullptr, 0, o);
      CHECK(V.tier_loops(o.first()).find("a read of a named vararg at a key that is not a constant") != std::string::npos);
    }
    CHECK(consistent(V));
  }

  // Table elements in the C tier (docs/notes/ast.md, "Table elements in the C tier"): a kernel or a loop reads the array part of a
  // table it is given (a parameter, a live local, an upvalue, a global). A key outside the array part, a hole and a value that is
  // not a number abandon the run, and the interpreter gives the value or the error. (The stores have the next section.)
  std::printf("-- table elements\n");
  {
    auto fn_state = [](State& S, const char* name) {
      nfcast::Closure* cl = S.load(std::string("return ") + name, "test", nullptr);
      Rets o;
      S.call(Value::function(cl), nullptr, 0, o);
      return S.tier_state(o.first());
    };
    const char* defs =
        "function tsum(t, n) local s = 0 for i = 1, n do s = s + t[i] end return s end\n"
        "function tdot(a, b, n) local s = 0.0 for i = 1, n do s = s + a[i] * b[i] end return s end\n"
        "function tat(t, k) return t[k] end\n"
        "function tinner(t, i) return t[i] * 2 end\n"
        "function touter(t, n) local s = 0 for i = 1, n do s = s + tinner(t, i) end return s end\n"
        "function tstore(t, n) for i = 1, n do t[i] = i end return n end\n"
        "function talias(t, n) local u = t return u[n] end\n"
        "ai, af = {}, {}\n"
        "for i = 1, 200 do ai[i] = (i * 37) % 101 af[i] = i * 0.25 end\n";
    // (pcall keeps the calls from being inlined, so each is the tier's to serve)
    const char* use =
        "local r = {}\n"
        "for k = 1, 6 do\n"
        "  r[#r + 1] = select(2, pcall(tsum, ai, 200)) + select(2, pcall(tsum, af, 200)) + select(2, pcall(tdot, ai, af, 200))\n"
        "  r[#r + 1] = select(2, pcall(tat, ai, k)) + select(2, pcall(touter, af, 100))\n"
        "end\n"
        "return table.concat(r, ' ')";
    State plain;
    plain.open_libs();
    eval(plain, defs);
    std::string want = eval(plain, use);
    State S;
    S.open_libs();
    S.feedback_warm = 1;  // an index node settles at its first evaluation
    tier_on(S, TierOptions::Sync, 2, cache);
    eval(S, defs);
    CHECK(eval(S, use) == want);
    CHECK(S.stats.tier_compiled >= 4 && S.stats.tier_failed == 0 && S.stats.tier_calls >= 20 && S.stats.tier_aborts == 0);
    CHECK(fn_state(S, "tsum").find("compiled ti->n") != std::string::npos);
    CHECK(fn_state(S, "tdot").find("compiled tti->f") != std::string::npos);
    CHECK(fn_state(S, "tat").find("compiled ti->n") != std::string::npos);
    CHECK(fn_state(S, "touter").find("compiled ti->n") != std::string::npos);
    // what the code leaves to the interpreter
    std::uint64_t aborts = S.stats.tier_aborts;
    same(plain, S, "return tat(ai, 0), tat(ai, 201), tat(ai, -1), pcall(tsum, ai, 201)", "keys outside the array part");
    same(plain, S, "local h = {1, 2, nil, 4} return tat(h, 3), tat(h, 4), pcall(tsum, h, 4)", "a hole");
    same(plain, S, "local s = {1, '2', 3, true} return tsum(s, 3), tat(s, 2), tat(s, 4), pcall(tsum, s, 4)", "values that are not numbers");
    same(plain, S, "local m = setmetatable({1, 2, 3}, {__index = function(t, k) return k * 100 end}) return tsum(m, 3), tsum(m, 5), tat(m, 9)", "a metatable");
    same(plain, S, "local hs = {[1] = 5, [2] = 6, [10] = 7} return tat(hs, 1), tat(hs, 10), pcall(tsum, hs, 2)", "the hash part");
    CHECK(S.stats.tier_aborts >= aborts + 8);
    std::uint64_t misses = S.stats.tier_guard_misses;
    same(plain, S, "return pcall(tat, 5, 1), pcall(tat, 'abc', 1), pcall(tsum, nil, 3), tat(ai, 2.0), pcall(tat, ai, 'x')", "another kind of argument");
    CHECK(S.stats.tier_guard_misses > misses);
    // a table that changes between the calls: the code reads arr and asize at every access
    same(plain, S, "local g = {} for i = 1, 50 do g[i] = i end local a = tsum(g, 50) for i = 51, 100 do g[i] = i * 1.5 end "
                   "local b = tsum(g, 100) g[60] = nil local ok = pcall(tsum, g, 100) g[60] = '60' return a, b, ok, tsum(g, 100)", "a table that grows");
    // a store is lowered too (the next section); a table in a local of the kernel is not
    eval(S, "for k = 1, 8 do tstore({}, 3) pcall(talias, ai, 1) end");
    CHECK(fn_state(S, "tstore").find("compiled ti->i") != std::string::npos);
    CHECK(fn_state(S, "talias").find("no value of a storable type") != std::string::npos);
    CHECK(consistent(S));

    // loops of a chunk, and tables in upvalues and globals
    const char* loop =
        "local a, f = {}, {}\n"
        "for i = 1, 300 do a[i] = (i * 37) % 101 f[i] = i * 0.25 end\n"
        "gt = f\n"
        "local function viaup(n) local s = 0 for i = 1, n do s = s + a[i] + gt[i] end return s end\n"
        "local h, w, c = 0, 0.0, 0\n"
        "for i = 2, 300 do\n"
        "  h = h + a[i] - a[i - 1]\n"
        "  w = w + f[i] * 0.25 + a[i]\n"
        "  local x, y = a[i], f[i]\n"
        "  if x > y then c = c + 1 end\n"
        "end\n"
        "local v1 = viaup(300)\n"
        "gt = a\n"
        "local v2 = viaup(300)\n"
        "gt = 5\n"
        "local ok = pcall(viaup, 300)\n"
        "local cnt = 0\n"
        "for i = 1, 305 do local v = a[i] if v then cnt = cnt + 1 end end\n"
        "return h, w, c, v1, v2, ok, cnt";
    State O;
    O.open_libs();
    O.feedback_warm = 1;
    tier_osr_on(O, TierOptions::Sync, 10, cache);
    CHECK(eval(O, loop) == eval_plain(loop));
    CHECK(O.stats.tier_compiled >= 2 && O.stats.tier_osr_runs >= 2 && O.stats.tier_failed == 0);
    CHECK(O.stats.tier_osr_bailouts >= 1 && O.stats.tier_guard_misses >= 1);  // the last loop reads past the array part; gt = 5
    CHECK(consistent(O));
  }

  // Table stores in the C tier (docs/notes/ast.md, "Table stores in the C tier"): a kernel or a loop stores numbers at integer keys
  // of the tables it is given. Every store is logged, and a run that is abandoned puts the old elements back before the
  // interpreter does it again; a long loop makes checkpoints and goes on from the last one.
  std::printf("-- table stores\n");
  {
    auto fn_state = [](State& S, const char* name) {
      nfcast::Closure* cl = S.load(std::string("return ") + name, "test", nullptr);
      Rets o;
      S.call(Value::function(cl), nullptr, 0, o);
      return S.tier_state(o.first());
    };
    const char* defs =
        "function fill(t, n) for i = 1, n do t[i] = i * 3 end return n end\n"
        "function ffill(t, n, x) for i = 1, n do t[i] = i * x end return n end\n"
        "function scale(t, n) for i = 1, n do t[i] = t[i] * 2 end return n end\n"
        "function hist(h, t, n) for i = 1, n do local k = t[i] % 8 + 1 h[k] = h[k] + 1 end return n end\n"
        "function put(t, k, v) t[k] = v return k end\n"
        "function two(a, b, n) for i = 1, n do a[i] = i b[i] = a[i] + 0.5 end return n end\n"
        "function dump(t, lo, hi) local r = {} for k = lo, hi do r[#r + 1] = tostring(t[k]) end return table.concat(r, ',') end\n"
        "function fdiv(t, n, d) for i = 1, n do t[i] = t[i] + 1 t[n + i] = i // (d - i) end return n end\n"
        "function fhole(t, u, n) for i = 1, n do t[i] = u[i] + 1 end return n end\n"
        "function putnil(t, k) t[k] = nil return k end\n"
        "function putstr(t, k) t[k] = 'x' return k end\n"
        "function putf(t, k, v) t[k + 0.5] = v return k end\n";
    State plain;
    plain.open_libs();
    eval(plain, defs);
    State S;
    S.open_libs();
    S.feedback_warm = 1;
    tier_on(S, TierOptions::Sync, 2, cache);
    eval(S, defs);
    // (pcall keeps the calls from being inlined; the first calls warm the functions up. None of them reads an element after its
    // loop: a function is lowered when its loop has run, and a read that has not been evaluated yet is not lowered)
    const char* warm =
        "local a, f, h = {}, {}, {0, 0, 0, 0, 0, 0, 0, 0}\n"
        "for k = 1, 4 do pcall(fill, a, 20) pcall(ffill, f, 20, 0.5) pcall(scale, a, 20) pcall(hist, h, a, 20) pcall(put, a, k, k) "
        "pcall(two, a, f, 20) pcall(fdiv, {1, 2, 3}, 3, 9) pcall(fhole, {}, {1, 2, 3}, 3) end\n"
        "return dump(a, 0, 21), dump(f, 0, 21), dump(h, 1, 8)";
    std::string want = eval(plain, warm);
    CHECK(eval(S, warm) == want);
    CHECK(fn_state(S, "fill").find("compiled ti->i") != std::string::npos);
    CHECK(fn_state(S, "ffill").find("compiled tif->i") != std::string::npos);
    CHECK(fn_state(S, "scale").find("compiled ti->i") != std::string::npos);
    CHECK(fn_state(S, "hist").find("compiled tti->i") != std::string::npos);
    CHECK(fn_state(S, "put").find("compiled tii->i") != std::string::npos);
    CHECK(fn_state(S, "two").find("compiled tti->i") != std::string::npos);
    CHECK(S.stats.tier_failed == 0 && S.stats.tier_aborts == 0 && S.stats.tier_store_undone == 0);
    std::uint64_t calls = S.stats.tier_calls;
    // appends, keys of the hash part, holes, a table that is given twice, floats and integers in one table
    same(plain, S, "local t = {} fill(t, 100) scale(t, 100) return dump(t, 1, 100), #t", "an append at every key");
    same(plain, S, "local t = {} put(t, 5, 1) put(t, 3, 2.5) put(t, -7, 3) put(t, 1, 4) put(t, 2, 5) put(t, 4, 6) put(t, 1 << 40, 7) "
                   "return dump(t, -8, 6), t[1 << 40], #t", "keys of the hash part");
    same(plain, S, "local t = {1, 2, 3} return two(t, t, 3), dump(t, 1, 3)", "one table given twice");
    same(plain, S, "local t = {} ffill(t, 10, 0.25) fill(t, 5) put(t, 7, 1 << 62) return dump(t, 1, 10), math.type(t[7]), math.type(t[8])", "both kinds of number");
    same(plain, S, "local h, t = {0, 0, 0, 0, 0, 0, 0, 0}, {} fill(t, 64) return hist(h, t, 64), dump(h, 1, 8)", "a histogram");
    CHECK(S.stats.tier_calls >= calls + 14 && S.stats.tier_aborts == 0 && S.stats.tier_store_undone == 0);
    // a run that fails after it stored: what it stored is put back, and the interpreter stores up to the error, and no further
    std::uint64_t aborts = S.stats.tier_aborts, undone = S.stats.tier_store_undone;
    same(plain, S, "local t = {10, 20, 30, 40, 50, 60} local ok, e = pcall(fdiv, t, 6, 4) return ok, e, dump(t, 1, 13), #t", "a division by zero half way");
    CHECK(S.stats.tier_aborts == aborts + 1 && S.stats.tier_store_undone == undone + 7);  // three iterations, and the first store of the fourth
    same(plain, S, "local t, u = {7, 7, 7, 7, 7}, {1, 2, nil, 4} local ok, e = pcall(fhole, t, u, 5) return ok, e, dump(t, 1, 5)", "a hole in what is read");
    same(plain, S, "local t = {'a', 'b', 'c'} local u = {1, 2, 'x'} local ok, e = pcall(fhole, t, u, 3) return ok, dump(t, 1, 3)", "strings that were stored over");
    same(plain, S, "local t = {} local u = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, false} local ok, e = pcall(fhole, t, u, 21) "
                   "local n = 0 for k in pairs(t) do n = n + 1 end return ok, e, n, #t, dump(t, 1, 22)", "appends that are undone and made again");
    CHECK(S.stats.tier_store_undone >= undone + 7 + 2 + 2 + 20);
    // what the code leaves to the interpreter: a table with a metatable, an argument of another kind
    aborts = S.stats.tier_aborts;
    same(plain, S, "local log = {} local m = setmetatable({}, {__newindex = function(t, k, v) log[#log + 1] = k rawset(t, k, v * 10) end}) "
                   "fill(m, 4) fill(m, 4) return dump(m, 1, 4), #log", "__newindex");
    same(plain, S, "local m = setmetatable({1, 2, 3}, {__index = function(t, k) return 0 end}) fill(m, 5) return dump(m, 1, 6)", "a metatable without __newindex");
    CHECK(S.stats.tier_aborts == aborts + 3);
    std::uint64_t misses = S.stats.tier_guard_misses;
    same(plain, S, "return pcall(fill, 5, 3), pcall(fill, 'abc', 3), pcall(put, {}, 'k', 1), pcall(put, {}, 1.0, 2), pcall(put, {}, 1, 'v')", "another kind of argument");
    CHECK(S.stats.tier_guard_misses > misses);
    // what is not lowered: a store of a value that is not a number, a key that is not an integer
    eval(S, "for k = 1, 6 do putnil({1, 2}, 1) putstr({}, 1) pcall(putf, {}, 1, 2) end");
    CHECK(fn_state(S, "putnil").find("ineligible") != std::string::npos);
    CHECK(fn_state(S, "putstr").find("ineligible") != std::string::npos);
    CHECK(fn_state(S, "putf").find("compiled") == std::string::npos);
    same(plain, S, "local t = {} put(t, 1, 5) local a = put(t, 2.0, 6) return a, dump(t, 1, 3), math.type(next(t))", "a float key with an integer value");
    CHECK(consistent(S));

    // `#t`: the border is what the interpreter finds, also in a table with holes after a run was undone (the appends that were undone
    // are taken off the array part again)
    {
      const char* lens =
          "function push(t, n) for i = 1, n do t[#t + 1] = i end return #t end\n"
          "function lenof(t) return #t end\n"
          "function pushdiv(t, u, n, d) for i = 1, n do u[i] = #t t[#t + 1] = i // (d - i) end return #t end\n";
      eval(plain, lens);
      eval(S, lens);
      eval(S, "for k = 1, 4 do push({}, 5) lenof({1, 2}) pushdiv({}, {}, 4, 9) end");
      CHECK(fn_state(S, "push").find("compiled ti->i") != std::string::npos);
      CHECK(fn_state(S, "lenof").find("compiled t->i") != std::string::npos);
      CHECK(fn_state(S, "pushdiv").find("compiled ttii->i") != std::string::npos);
      std::uint64_t a0 = S.stats.tier_aborts;
      same(plain, S, "local t = {} for k = 1, 100 do t[k] = k end for k = 100, 41, -1 do t[k] = nil end return lenof(t), push(t, 7), dump(t, 38, 49)", "nils at the end of the array part");
      same(plain, S, "local t = {1, 2, nil, nil, 5, nil, 7, 8} return lenof(t), push(t, 3), dump(t, 1, 14)", "the border of a table with holes");
      CHECK(S.stats.tier_aborts == a0);
      same(plain, S, "local t, u = {1, nil, 3, nil, 5, 6}, {} local ok, e = pcall(pushdiv, t, u, 9, 5) return ok, e, #t, dump(t, 1, 14), dump(u, 1, 9)", "appends that are undone, with holes");
      // key 4 is in the hash part and the append at 3 would take it over: left to the interpreter
      same(plain, S, "local t, u = {1, 2}, {} t[4] = 4 t[5] = 5 local ok, e = pcall(pushdiv, t, u, 9, 3) return ok, e, #t, dump(t, 1, 9), dump(u, 1, 9)", "an append that joins the hash part");
      CHECK(S.stats.tier_aborts == a0 + 2);
      same(plain, S, "return lenof(setmetatable({1}, {__len = function() return 9 end})), lenof('four'), pcall(lenof, 4)", "__len, a string, a number");
      CHECK(consistent(S));
    }

    // an undo log that is too small for a call: the version is given up, the function stays the interpreter's and its loop is
    // taken over instead
    {
      State L;
      L.open_libs();
      L.feedback_warm = 1;
      TierOptions o;
      o.mode = TierOptions::Sync;
      o.threshold = 2;
      o.loop_threshold = 50;
      o.cache_dir = cache;
      o.osr = true;
      o.store_log = 64;
      o.store_ckpt = 16;
      L.enable_tier(o);
      eval(L, defs);
      const char* big = "local t = {} for k = 1, 5 do fill(t, 1000) scale(t, 1000) end return dump(t, 995, 1001), #t";
      CHECK(eval(L, big) == eval(plain, big));
      CHECK(fn_state(L, "fill").find("compiled") == std::string::npos);
      CHECK(L.stats.tier_store_undone >= 64 && L.stats.tier_osr_runs >= 2);
      CHECK(consistent(L));
    }

    // loops that are taken over: checkpoints, and an abandon that goes on from the last one
    const char* loop =
        "local t, u, n = {}, {}, 0\n"
        "for i = 1, 3000 do t[i] = i % 13 u[i] = i * 0.5 end\n"
        "local i = 0\n"
        "while i < 3000 do i = i + 1 t[i] = t[i] + u[i] n = n + 1 end\n"
        "repeat i = i - 1 u[i + 1] = t[i + 1] * 2 until i == 0\n"
        "u[2500] = 'x'\n"
        "local ok, e = pcall(function() for j = 1, 3000 do t[j] = u[j] + j n = n + 1 end end)\n"
        "local s = 0\n"
        "for j = 1, 2499 do s = s + t[j] end\n"
        "for x = 1.0, 2000.0 do local k = n % 1000 + 1 t[k] = x n = n + 1 end\n"
        "return ok, n, s, t[2499], t[2500], t[2501], #t, t[1], t[1000], math.type(t[7])";
    for (unsigned ck : {512u, 1u, 7u}) {
      State O;
      O.open_libs();
      O.feedback_warm = 1;
      TierOptions o;
      o.mode = TierOptions::Sync;
      o.threshold = 10;
      o.loop_threshold = 10;
      o.cache_dir = cache;
      o.osr = true;
      o.store_ckpt = ck;
      O.enable_tier(o);
      CHECK(eval(O, loop) == eval_plain(loop));
      CHECK(O.stats.tier_failed == 0 && O.stats.tier_osr_runs >= 5);
      // the loop that fails at j = 2500 goes on from its last checkpoint: at most the stores since then are undone and made again
      CHECK(O.stats.tier_osr_resumes >= 1 && O.stats.tier_store_undone <= ck + 2);
      CHECK(consistent(O));
    }

    // a store in code that calls a native function with a signature is refused (the native would run twice when the stores are
    // undone and made again), and so is one in a count build
    {
      State N;
      N.open_libs();
      N.feedback_warm = 1;
      reg_natives(N);
      tier_on(N, TierOptions::Sync, 2, cache);
      g_calls = 0;
      CHECK(eval(N, "local function sn(t, n) for i = 1, n do t[i] = bump(1) end return n end local t = {} "
                    "for k = 1, 6 do sn(t, 4) end return sn, #t, t[4]").find(",4,24") != std::string::npos);
      CHECK(g_calls == 24);
      CHECK(N.stats.tier_compiled == 0);
    }
  }

  std::printf("-- environment\n");
  {
    State S;
    S.open_libs();
    TierOptions o;
    o.mode = TierOptions::Off;
    S.enable_tier(o);
    CHECK(S.tier == nullptr);
    CHECK(eval(S, "return 1") == "1");
  }

  // The pathb-jit route (docs/notes/ast.md, "Compiling", "In process through pathb-jit"): the unit's IL is compiled in this process.
  // It needs build/pathb-jit/libpathb-jit.so (ruby scripts/pathb-jit.rb); without it every unit goes the shared-object way, which
  // is all that is checked then.
  std::printf("-- the pathb-jit route: code made in process, its caches, a function that never returns, the upgrade to the shared object\n");
  {
    const char* fib = "local function f(n) if n < 2 then return n end return f(n - 1) + f(n - 2) end return f(20)";
    TierOptions o;
    o.mode = TierOptions::Sync;
    o.threshold = o.loop_threshold = 1;
    o.cache_dir = temp_dir("cacheq");
    o.osr = false;
    o.route = TierOptions::Jit;
    State S;
    S.open_libs();
    S.enable_tier(o);
    CHECK(eval(S, fib) == "6765");
    CHECK(S.stats.tier_compiled == 1 && S.stats.tier_failed == 0 && S.stats.tier_calls == 1);
    if (S.stats.tier_jit == 0) {
      CHECK(S.stats.tier_jit_fallbacks == 1 && S.stats.tier_compiles == 1);  // the shared object served
      std::printf("   (no pathb-jit here: the unit was a shared object, and the rest of the section is skipped)\n");
    } else {
      CHECK(S.stats.tier_jit == 1 && S.stats.tier_jit_fallbacks == 0 && S.stats.tier_compiles == 1);
      // a run that is abandoned leaves the code by longjmp, as it leaves a shared object's
      CHECK(eval(S, "local function d(a, b) return a // b end return pcall(d, 1, 0)") == "false,test:1: attempt to divide by zero");
      CHECK(S.stats.tier_jit == 2 && S.stats.tier_aborts == 1);
      CHECK(consistent(S));
      {  // a second State: the IL and pathb-jit's machine code are in the caches, and no child runs
        State U;
        U.open_libs();
        U.enable_tier(o);
        CHECK(eval(U, fib) == "6765");
        CHECK(U.stats.tier_compiles == 0 && U.stats.tier_cache_hits == 1 && U.stats.tier_jit == 1 && U.stats.tier_calls == 1);
      }
      {  // in the background: the child writes the IL, and the call that finds it ended compiles it here
        State A;
        A.open_libs();
        TierOptions a = o;
        a.mode = TierOptions::Async;
        A.enable_tier(a);
        eval(A, "function tri(n) if n == 0 then return 0 end return n + tri(n - 1) end");
        CHECK(eval(A, "return tri(10)") == "55");
        A.tier_wait();
        CHECK(eval(A, "return tri(100)") == "5050");
        CHECK(A.stats.tier_jit == 1 && A.stats.tier_jit_fallbacks == 0 && A.stats.tier_calls >= 1 && A.stats.tier_failed == 0);
      }
      {  // a unit with a function that never returns (pathb-jit did not take one: MIR's inliner) is compiled in process as any
        const char* spin = "local function spin2(n) while true do n = n + 1 end return n end local function add(x, y) return x + y end "
                           "function g2(a) return add(1 // a, spin2(0)) end return pcall(g2, 0)";
        alarm(120);
        State R;
        R.open_libs();
        R.enable_tier(o);
        CHECK(eval(R, spin) == "false,test:1: attempt to divide by zero");
        CHECK(R.stats.tier_jit == 1 && R.stats.tier_jit_fallbacks == 0 && R.stats.tier_compiled == 1 && R.stats.tier_compiles == 1);
        alarm(0);
      }
      {  // the upgrade: pathb-jit's code runs at once, the shared object is built in the background (in Sync mode too) and takes the
         // calls once it is loaded; the next State finds the shared object and makes no IL
        TierOptions g = o;
        g.upgrade = true;
        g.cache_dir = temp_dir("cacheq2");
        const char* sum = "function h(n) local s = 0 for i = 1, n do s = s + i end return s end return h(10)";
        State G;
        G.open_libs();
        G.enable_tier(g);
        CHECK(eval(G, sum) == "55");
        CHECK(G.stats.tier_jit == 1 && G.stats.tier_compiled == 1 && G.stats.tier_calls == 1);
        G.tier_wait();
        CHECK(G.stats.tier_jit_upgrades == 1 && G.stats.tier_compiled == 1 && G.stats.tier_compiles == 2 && G.stats.tier_failed == 0);
        CHECK(eval(G, "return h(100)") == "5050");
        CHECK(G.stats.tier_calls == 2);
        State H;
        H.open_libs();
        H.enable_tier(g);
        CHECK(eval(H, sum) == "55");
        CHECK(H.stats.tier_jit == 0 && H.stats.tier_jit_fallbacks == 0 && H.stats.tier_compiles == 0 && H.stats.tier_cache_hits == 1);
      }
    }
  }

  // The IL route (docs/notes/ast.md, "The IL written by the tier"): the tier writes the unit's IL from the lowered form, and
  // pathb-jit compiles it here. No process is started, so the driver of these States is one that does not exist. It needs
  // build/pathb-jit/libpathb-jit.so; without it every unit is offered to the two other routes, which is all that is checked then.
  std::printf("-- the IL route: no child process, pathb-jit's cache, loops taken over, natives, tail calls, and the way back to the C++ routes\n");
  {
    const char* fib = "local function f(n) if n < 2 then return n end return f(n - 1) + f(n - 2) end return f(20)";
    TierOptions o;
    o.mode = TierOptions::Sync;
    o.threshold = o.loop_threshold = 1;
    o.cache_dir = temp_dir("cacheil");
    o.route = TierOptions::Il;
    o.driver = "/nonexistent/dir/nfcxx";
    State S;
    S.open_libs();
    S.enable_tier(o);
    CHECK(eval(S, fib) == "6765");
    if (S.stats.tier_il == 0) {
      CHECK(S.stats.tier_il_fallbacks == 1 && S.stats.tier_jit_fallbacks == 1 && S.stats.tier_failed == 1);  // offered to both, and there is no driver
      std::printf("   (no pathb-jit here: the rest of the section is skipped)\n");
    } else {
      CHECK(S.stats.tier_il == 1 && S.stats.tier_il_fallbacks == 0 && S.stats.tier_jit == 0 && S.stats.tier_compiled == 1 && S.stats.tier_failed == 0);
      CHECK(S.stats.tier_compiles == 1 && S.stats.tier_cache_hits == 0 && S.stats.tier_calls == 1);
      // a run that is abandoned leaves the code by longjmp, and the interpreter finds the error
      CHECK(eval(S, "local function d(a, b) return a // b end return pcall(d, 1, 0)") == "false,test:1: attempt to divide by zero");
      CHECK(eval(S, "local function m(a, b) return a % b end return pcall(m, 1, 0)") == "false,test:1: attempt to perform 'n%0'");
      CHECK(S.stats.tier_il == 3 && S.stats.tier_aborts == 2);
      CHECK(consistent(S));
      {  // a second State: the IL is written again (it is not kept), and its machine code is in pathb-jit's cache
        State U;
        U.open_libs();
        U.enable_tier(o);
        CHECK(eval(U, fib) == "6765");
        CHECK(U.stats.tier_compiles == 0 && U.stats.tier_cache_hits == 1 && U.stats.tier_il == 1 && U.stats.tier_calls == 1);
      }
      {  // in the background there is nothing to wait for: the code is there when the call that asked for it goes on
        State A;
        A.open_libs();
        TierOptions a = o;
        a.mode = TierOptions::Async;
        A.enable_tier(a);
        eval(A, "function tri(n) if n == 0 then return 0 end return n + tri(n - 1) end");
        CHECK(eval(A, "return tri(10)") == "55");
        CHECK(A.stats.tier_il == 1 && A.stats.tier_calls >= 1 && A.stats.tier_failed == 0);
      }
      // What the writer covers, against the interpreter: the kinds of numbers, the operators that abandon a run, loops with every
      // kind of bound, a loop that is taken over and returns, a number of either kind through a call, tail calls as jumps, the
      // math functions, table elements, an upvalue that is assigned, `~>>`.
      const char* progs[] = {
          "local function k(a, b) local s = a for i = 1, 20 do if i % 3 == 0 then s = s + b / 2 else s = s * 3 % 1000003 end end return s end "
          "return k(1, 2), k(1.5, 2), k(7, 0.25), k(-3, -4)",
          "local function k(a, b) return (a << b) + (a >> b) + (a ~>> b) + (a & b) - (a | b) + (a ~ b) + ~a end "
          "return k(5, 2), k(-5, 2), k(-5, 63), k(-5, 64), k(-5, -1), k(1, -64), k(3, 70), pcall(k, 1.5, 2), k(4.0, 1)",
          "local function k(a, b) if a < b then return 1 elseif a <= b then return 2 elseif a == b then return 3 end return a > b and 4 or 5 end "
          "local x = 9007199254740993 return k(x, 2^53), k(2^53, x), k(x, x + 0.0), k(1, 0/0), k(0/0, 1), k(-x, -2^53), k(1, 1.0), k(2, 1)",
          "local function k(a, b, c) local n = 0 for i = a, b, c do n = n + 1 if n > 6 then break end end return n end "
          "return k(1, 5, 1), k(5, 1, -2), k(1, 5.5, 2), k(1, 1/0, 1), k(1, -1/0, 1), k(1.0, 2, 0.25), k(1, 0/0, 1), pcall(k, 1, 2, 0), "
          "k(math.maxinteger - 1, math.maxinteger, 1), k(math.mininteger, math.mininteger + 5, 3), k(0.5, 0/0, 1)",
          "local function sq(x) return x * x end local function acc(n, d) local s = 0 for i = 1, n do s = s + sq(i) * d end return s end "
          "return acc(0, 0.5), acc(4, 0.5), acc(4, 2)",
          "local function even(n) if n == 0 then return true end return odd(n - 1) end function odd(n) if n == 0 then return false end return even(n - 1) end "
          "ev = even return ev(10000), odd(7), odd(100001)",
          "local function down(n, a) if n == 0 then return a end return down(n - 1, a + n) end return down(100000, 0), down(3, 0.5)",
          "local fl, mx, mn, ab, sq, fm = math.floor, math.max, math.min, math.abs, math.sqrt, math.fmod "
          "local function k(x, y) return fl(x) + mx(x, y, 2) - mn(x, 1.5) + ab(y) + sq(ab(x)) + fm(x, y) end "
          "return k(7, 2), k(7.5, -2), k(-7, 2.5), pcall(k, 2^70, 1), pcall(k, 1, 0), k(-0.0, 3)",
          "local t = {1, 2.5, 3, 4.5} local function k(t, n) local s = 0 for i = 1, n do s = s + t[i] end return s end "
          "return k(t, 1), k(t, 4), pcall(k, t, 5), k(t, 2)",
          "local u = 0 local function bump(n) for i = 1, n do u = u + i end return u end local a = bump(4) u = u + 0.5 return a, bump(3), u",
          "local function k(n) local s, i = 0, 0 while true do i = i + 1 if i > n then return s end if i % 2 == 0 then goto next end s = s + i ::next:: end end "
          "local x = 0 for i = 1, 50 do x = x + i // 3 if x > 300 then break end end local y = 0.5 for d = 1, 3, 0.5 do y = y + d end return k(9), x, y",
      };
      State P;
      P.open_libs();
      State I;
      I.open_libs();
      TierOptions w = o;
      w.cache_dir = temp_dir("cacheil2");
      I.enable_tier(w);
      for (const char* p : progs) same(P, I, p, "the IL route");
      CHECK(I.stats.tier_il >= 12 && I.stats.tier_il_fallbacks == 0 && I.stats.tier_jit == 0 && I.stats.tier_failed == 0);
      CHECK(I.stats.tier_calls >= 30 && I.stats.tier_aborts >= 4 && I.stats.tier_osr_runs >= 2);
      CHECK(consistent(I));
      {  // natives with a tier signature: called through the engine, and replayed when the run is abandoned
        State N;
        N.open_libs();
        reg_natives(N);
        N.enable_tier(w);
        same_calls(N, "local function k(n) local s = 0 for i = 1, n do s = s + bump(i) end return s end return k(5), k(3)", "natives on the IL route");
        CHECK(N.stats.tier_il >= 1 && N.stats.tier_native_calls >= 8 && N.stats.tier_il_fallbacks == 0);
      }
      {  // the way back: only the first unit is written as IL; the second is offered to the C++ routes, which have no driver here
        TierOptions b = o;
        b.il_max = 1;
        b.cache_dir = temp_dir("cacheil3");
        State B;
        B.open_libs();
        B.enable_tier(b);
        CHECK(eval(B, "local function p(a) return a + 1 end local function q(a) return a * 2 end return p(1), q(4), p(2), q(5)") == "2,8,3,10");
        CHECK(B.stats.tier_il == 1 && B.stats.tier_il_fallbacks == 1 && B.stats.tier_compiled == 1 && B.stats.tier_failed == 1);
      }
      {  // no pathb-jit: every unit is offered to the C++ routes
        TierOptions b = o;
        b.jit_lib = "/nonexistent/libpathb-jit.so";
        b.cache_dir = temp_dir("cacheil4");
        State B;
        B.open_libs();
        B.enable_tier(b);
        CHECK(eval(B, fib) == "6765");
        // (the library is loaded once per process, so a State after the ones above still has it; then the unit is written as IL)
        CHECK(B.stats.tier_il + B.stats.tier_il_fallbacks == 1 && B.stats.tier_compiled == B.stats.tier_il);
      }
    }
  }

  remove_dirs();
  if (failures) std::printf("%d of %d check(s) failed\n", failures, checks);
  else std::printf("all %d checks passed\n", checks);
  return failures ? 1 : 0;
}
