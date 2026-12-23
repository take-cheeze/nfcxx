// A host that reports the bytes of its natives and host objects (State::report_bytes; docs/notes/ast.md, "Counts per line"), for
// tests/ast/counts/guest.py. The script's line numbers are the ones guest.py expects.
#include <cstdio>
#include <cstdlib>

#include "nfcast.hpp"

using nfcast::Args;
using nfcast::Rets;
using nfcast::State;
using nfcast::Value;

namespace {

const char kSinkKey = 0;

struct Put : nfcast::HostMember {
  Put() { is_method = true; }
  Value get(State&, nfcast::HostObject*) override { return Value(); }
  void set(State& S, nfcast::HostObject*, const Value&) override { S.rt_error("cannot assign to a method"); }
  void call(State& S, nfcast::HostObject*, Args a, Rets&) override {
    if (a.n > 0 && a.v[0].t == nfcast::T_STR) S.report_bytes(0, a.v[0].s()->len);
  }
};
struct Size : nfcast::HostMember {
  Value get(State& S, nfcast::HostObject*) override {
    S.report_bytes(8, 0);
    return Value::integer(1);
  }
  void set(State& S, nfcast::HostObject*, const Value&) override { S.report_bytes(0, 8); }
  void call(State& S, nfcast::HostObject*, Args, Rets&) override { S.rt_error("not a method"); }
};
Put put;
Size size;

struct Sink : nfcast::HostObject {
  Sink() {}  // user-provided: Path B's SSA route refuses the zeroed temporary of a value-initialized `new Sink()`
  const void* type_key() const override { return &kSinkKey; }
  nfcast::HostMember* member(State&, nfcast::String* name) override {
    if (name->view() == "put") return &put;
    if (name->view() == "size") return &size;
    return nullptr;
  }
};

// consume(s): the host reads s whole
void consume(State& S, Args a, Rets&, nfcast::Native&) {
  if (a.n > 0 && a.v[0].t == nfcast::T_STR) S.report_bytes(a.v[0].s()->len, 0);
}
// each(f, s): calls f twice, then reports; the bytes are the caller's line, not f's
void each(State& S, Args a, Rets&, nfcast::Native&) {
  Rets out;
  S.call(a[0], nullptr, 0, out);
  S.call(a[0], nullptr, 0, out);
  S.report_bytes(100, 10);
}
// tap(i): a native compiled code could call (Native::tier_sig), which reports eight bytes; a count run leaves its callers interpreted
void tap(State& S, Args a, Rets& out, nfcast::Native&) {
  S.report_bytes(8, 0);
  out.push(a[0]);
}

const char kScript[] =
    "local function f()\n"          // 1
    "  consume('ab')\n"             // 2
    "end\n"                         // 3
    "consume('hello')\n"            // 4
    "each(f, 'x')\n"                // 5
    "sink:put('abc')\n"             // 6
    "sink.size = sink.size + 1\n"   // 7
    "for i = 1, 3 do\n"             // 8
    "  consume('1234567')\n"        // 9
    "end\n"                         // 10
    "local function k(i)\n"         // 11
    "  return tap(i) + 1\n"         // 12
    "end\n"                         // 13
    "for i = 1, 50 do k(i) end\n"   // 14
    "local function g()\n"          // 15
    "  return K\n"                  // 16
    "end\n"                         // 17
    "for i = 1, 50 do g() end\n";   // 18

}  // namespace

int main() {
  State S;
  S.open_libs();
  S.globals->set_str(S, S.str("consume"), Value::function(S.new_native(consume, "consume")));
  S.globals->set_str(S, S.str("each"), Value::function(S.new_native(each, "each")));
  S.globals->set_str(S, S.str("sink"), Value::host(S.new_host<Sink>()));
  nfcast::Native* t = S.new_native(tap, "tap");
  t->tier_sig = "i>i";
  S.globals->set_str(S, S.str("tap"), Value::function(t));
  S.globals->set_str(S, S.str("K"), Value::integer(1));
  std::string err;
  nfcast::Closure* cl = S.load(kScript, "guest", &err);
  if (!cl) {
    std::printf("%s\n", err.c_str());
    return 1;
  }
  S.pin(Value::function(cl));
  Rets out;
  S.call(Value::function(cl), nullptr, 0, out);
  S.report_bytes(1000, 1000);  // no script running: dropped
  // With the tier on (NFCAST_TIER) the loops at lines 14 and 18 are compiled; in a count run the first, which calls tap, is not.
  std::printf("done\n");
  if (std::getenv("NFCAST_TIER"))
    std::fprintf(stderr, "compiled=%llu native_calls=%llu %s\n", static_cast<unsigned long long>(S.stats.tier_compiled),
               static_cast<unsigned long long>(S.stats.tier_native_calls), S.tier_loops(Value::function(cl)).c_str());
  return 0;
}
