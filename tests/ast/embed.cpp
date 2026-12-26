// An embedding without the native tiers (lib/ast/nfcast_notier.cpp): a host function, a Lua 5.1 program and its error.
#include <cstdio>

#include "nfcast_impl.hpp"

using namespace nfcast;

static int failures = 0;
static void check(const char* what, const std::string& got, const std::string& want) {
  if (got == want) return;
  std::printf("FAIL %s: got '%s', want '%s'\n", what, got.c_str(), want.c_str());
  ++failures;
}

static std::string said;
static void host_say(State& S, Args a, Rets& r, Native&) {
  for (int i = 0; i < a.n; ++i) said += S.tostring(a.v[i]) + ";";
  r.push(Value::integer(a.n));
}

static std::string run(State& S, const char* code) {
  std::string err;
  Closure* c = S.load(code, "test", &err);
  if (!c) return err;
  try {
    Rets out;
    S.call(Value::function(c), nullptr, 0, out);
    return S.tostring(out.first());
  } catch (const Thrown& t) {
    return "error: " + S.tostring(t.v);
  }
}

int main() {
  State S;
  S.lua51 = true;
  S.open_libs();
  TierOptions o;
  o.mode = TierOptions::Sync;
  S.enable_tier(o);
  check("tier stays off", S.tier_options().mode == TierOptions::Off ? "off" : "on", "off");
  register_function(S, S.globals, "", "say", host_say);
  check("host call", run(S, "return say(10 / 2, 'x', nil)"), "3");
  check("host arguments", said, "5;x;nil;");
  check("loop", run(S, "local s = 0 for i = 1, 100000 do s = s + i / 2 end return s"), "2500025000");
  check("closures", run(S, "local t = {} for i = 1, 3 do t[i] = function() return i end end return t[1]() + t[3]()"), "4");
  check("runtime error", run(S, "local t = nil return t.x"), "error: test:1: attempt to index a nil value (local 't')");
  check("syntax error", run(S, "x ="), "test:1: unexpected symbol near <eof>");
  if (!failures) std::printf("embed: ok\n");
  return failures != 0;
}
