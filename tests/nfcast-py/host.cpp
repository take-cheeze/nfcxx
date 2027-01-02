// nfcast-py through its host API (tests/nfcast-py/run.sh): a native that suspends the running Python, resumed with
// values; throw_into and abandon (finally blocks run); suspension refused in a nested call; host objects; walking the
// globals after a run; pinned values across collections. NFCAST_PY_GC_STRESS=1 collects at every safe point.
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "nfcast_py.hpp"

using namespace nfcast::py;

static int failures = 0, checks = 0;

#define CHECK(cond, ...)                              \
  do {                                                \
    checks++;                                         \
    if (!(cond)) {                                    \
      failures++;                                     \
      fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
      fprintf(stderr, __VA_ARGS__);                   \
      fprintf(stderr, "\n");                          \
    }                                                 \
  } while (0)

struct Host {
  std::vector<std::string> paused;  // repr of each pause() argument, in order
};

static NRes pause_fn(State& S, const CallArgs& a, void* data) {
  Host* h = static_cast<Host*>(data);
  h->paused.push_back(a.npos ? S.repr(a.pos[0]) : std::string("()"));
  return NRes::suspend();
}

static void setup(State& S, Host& h) {
  const char* stress = getenv("NFCAST_PY_GC_STRESS");
  S.gc_stress = stress && *stress == '1';
  S.def_builtin("pause", S.native("pause", pause_fn, &h));
}

static std::string err_of(const Result& r) { return r.exc_type + ": " + r.message; }

// Runs SRC; at each suspension resumes with what ANSWER returns for the pause argument.
template <class F>
static Result drive(State& S, Host& h, const char* src, F answer, int limit = 100) {
  Result r = S.exec(src, "<host-test>");
  while (r.status == Result::Suspended && limit-- > 0) r = S.resume(r.task, answer(h.paused.back()));
  return r;
}

static std::string repr_global(State& S, const char* name) {
  Value v = S.get_global(name);
  return v.is_null() ? std::string("<unset>") : S.repr(v);
}

static void test_resume() {
  State S;
  Host h;
  setup(S, h);
  const char* src = R"PY(
log = []
def nested(n):
    return pause(("nested", n)) * 10
def gen():
    for i in range(2):
        v = yield pause(("gen", i))
        log.append(("sent", v))
total = 0
for i in range(3):
    total += pause(("loop", i))
total += nested(7)
g = gen()
log.append(next(g))
log.append(g.send("s1"))
try:
    log.append(g.send("s2"))
except StopIteration:
    log.append("gen done")
try:
    log.append(pause(("try", 0)))
finally:
    log.append("finally ran")
keys = sorted([3, 1, 2], key=lambda x: pause(("key", x)))
)PY";
  Result r = drive(S, h, src, [&](const std::string& arg) -> Value {
    if (arg == "('loop', 0)") return Value::integer(1);
    if (arg == "('loop', 1)") return Value::integer(2);
    if (arg == "('loop', 2)") return Value::integer(3);
    if (arg == "('nested', 7)") return Value::integer(5);
    if (arg == "('gen', 0)") return S.str("g0");
    if (arg == "('gen', 1)") return S.str("g1");
    if (arg == "('try', 0)") return S.str("t");
    if (arg.rfind("('key', ", 0) == 0) return Value::integer(-(arg[8] - '0'));  // reverse order
    return Value();
  });
  CHECK(r.status == Result::Done, "resume program: %s", err_of(r).c_str());
  std::string order;
  for (auto& p : h.paused) order += p + ";";
  CHECK(order == "('loop', 0);('loop', 1);('loop', 2);('nested', 7);('gen', 0);('gen', 1);('try', 0);('key', 3);('key', 1);('key', 2);",
        "pause order: %s", order.c_str());
  CHECK(repr_global(S, "total") == "56", "total: %s", repr_global(S, "total").c_str());
  CHECK(repr_global(S, "log") == "['g0', ('sent', 's1'), 'g1', ('sent', 's2'), 'gen done', 't', 'finally ran']", "log: %s",
        repr_global(S, "log").c_str());
  CHECK(repr_global(S, "keys") == "[3, 2, 1]", "keys sorted by a suspending key: %s", repr_global(S, "keys").c_str());

  // the host walks the globals as it would for a save
  std::vector<std::string> seen;
  S.items(S.globals(), [&](Value k, Value v) {
    if (S.kind(v) == Kind::Int || S.kind(v) == Kind::List) seen.push_back(std::string(S.str_view(k)) + ":" + S.type_name(v));
  });
  std::string walked;
  for (auto& s : seen) walked += s + " ";
  CHECK(walked == "log:list total:int i:int keys:list ", "walked globals: %s", walked.c_str());
  Value log = S.get_global("log");
  CHECK(S.kind(log) == Kind::List && S.len(log) == 7, "log is a list of 7");
  Value first = S.item(log, 0);
  CHECK(S.kind(first) == Kind::Str && S.str_view(first) == "g0", "log[0] is 'g0'");
  Value second = S.item(log, 1);
  CHECK(S.kind(second) == Kind::Tuple && S.len(second) == 2 && S.str_view(S.item(second, 1)) == "s1", "log[1] is a tuple");

  Result e = S.eval("total * 2 + len(log)");
  CHECK(e.status == Result::Done && S.kind(e.value) == Kind::Int && e.value.i == 119, "eval: %s", S.repr(e.value).c_str());
  Result bad = S.eval("undefined_thing + 1");
  CHECK(bad.status == Result::Error && bad.exc_type == "NameError" && bad.message == "name 'undefined_thing' is not defined",
        "eval error: %s", err_of(bad).c_str());
  CHECK(!bad.traceback.empty(), "eval error has a traceback");
  Result syn = S.exec("x = (1,\n", "<syn>");
  CHECK(syn.status == Result::Error && syn.exc_type == "SyntaxError", "syntax error: %s", err_of(syn).c_str());
}

static void test_throw_and_abandon() {
  State S;
  Host h;
  setup(S, h);
  const char* src = R"PY(
events = []
def work():
    try:
        events.append("start")
        pause("a")
        events.append("not reached")
    except ValueError as e:
        events.append("caught " + str(e))
        pause("b")
        events.append("not reached either")
    finally:
        events.append("finally")
work()
)PY";
  Result r = S.exec(src, "<throw>");
  CHECK(r.status == Result::Suspended && h.paused.back() == "'a'", "suspended at a");
  r = S.throw_into(r.task, "ValueError", "boom");
  CHECK(r.status == Result::Suspended && h.paused.back() == "'b'", "suspended at b after the throw: %s", err_of(r).c_str());
  Task* t = r.task;
  S.abandon(t);
  CHECK(repr_global(S, "events") == "['start', 'caught boom', 'finally']", "events: %s", repr_global(S, "events").c_str());
  Result again = S.resume(t, Value());
  CHECK(again.status == Result::Error, "an abandoned task does not resume");

  // an exception the script does not catch comes out of resume as an error
  r = S.exec("def f():\n    pause(1)\n    return 1 // 0\nf()\n", "<err>");
  CHECK(r.status == Result::Suspended, "suspended in f");
  r = S.resume(r.task, Value());
  CHECK(r.status == Result::Error && r.exc_type == "ZeroDivisionError", "error after resume: %s", err_of(r).c_str());
  CHECK(r.traceback.size() == 2 && r.traceback[1].find("in f") != std::string::npos, "traceback: %zu lines", r.traceback.size());

  // abandon inside a generator: the generator's finally runs, then the caller's
  const char* src2 = R"PY(
out = []
def g():
    try:
        yield 1
        pause("in gen")
        yield 2
    finally:
        out.append("gen finally")
def run():
    it = g()
    try:
        for x in it:
            out.append(x)
    finally:
        out.append("run finally")
run()
)PY";
  r = S.exec(src2, "<abandon-gen>");
  CHECK(r.status == Result::Suspended && h.paused.back() == "'in gen'", "suspended in the generator");
  S.abandon(r.task);
  CHECK(repr_global(S, "out") == "[1, 'gen finally', 'run finally']", "out: %s", repr_global(S, "out").c_str());

  // except clauses do not see an abandon; with exits run and cannot suppress it
  const char* src3 = R"PY(
seen = []
class Ctx:
    def __enter__(self):
        return self
    def __exit__(self, *a):
        seen.append("exit")
        return True
def h():
    with Ctx():
        try:
            pause("w")
        except BaseException:
            seen.append("caught?")
    seen.append("after with?")
h()
)PY";
  r = S.exec(src3, "<abandon-with>");
  CHECK(r.status == Result::Suspended, "suspended in with");
  S.abandon(r.task);
  CHECK(repr_global(S, "seen") == "['exit']", "seen: %s", repr_global(S, "seen").c_str());

  // a generator held only by an abandoned task is closed by the collection that follows
  const char* src4 = R"PY(
closed = []
def held():
    try:
        yield 1
        yield 2
    finally:
        closed.append("held closed")
def owner():
    it = held()
    next(it)
    pause("owner")
owner()
)PY";
  r = S.exec(src4, "<abandon-held>");
  CHECK(r.status == Result::Suspended, "suspended in owner");
  S.abandon(r.task);
  CHECK(repr_global(S, "closed") == "['held closed']", "closed: %s", repr_global(S, "closed").c_str());
}

static NRes call_back(State& S, const CallArgs& a, void*) {
  // a native calling Python: nested, so the Python may not suspend
  Result r = S.call(a.pos[0], {});
  if (r.status == Result::Error) return S.error(r.exc_type, r.message);
  return NRes::ret(r.value);
}

static void test_nested_refusal() {
  State S;
  Host h;
  setup(S, h);
  S.def_builtin("call_back", S.native("call_back", call_back));
  Result r = S.exec("def f():\n    return pause('nested')\ntry:\n    call_back(f)\nexcept RuntimeError as e:\n    msg = str(e)\n", "<nested>");
  CHECK(r.status == Result::Done, "nested refusal: %s", err_of(r).c_str());
  CHECK(repr_global(S, "msg").find("cannot suspend inside a nested call") != std::string::npos, "msg: %s", repr_global(S, "msg").c_str());
  // __repr__ runs nested too
  r = S.exec("class R:\n    def __repr__(self):\n        return pause('repr')\ntry:\n    repr(R())\nexcept RuntimeError:\n    ok = True\n", "<nested-repr>");
  CHECK(r.status == Result::Done && repr_global(S, "ok") == "True", "repr refusal: %s", err_of(r).c_str());
  // a host call of a Python function is a task of its own and may suspend
  S.exec("def ask(q):\n    a = pause(q)\n    return a + '!'\n", "<ask>");
  r = S.call(S.get_global("ask"), {S.str("name?")});
  CHECK(r.status == Result::Suspended && h.paused.back() == "'name?'", "call suspended");
  r = S.resume(r.task, S.str("Ann"));
  CHECK(r.status == Result::Done && S.str_view(r.value) == "Ann!", "call result: %s", S.repr(r.value).c_str());
}

// A Ren'Py-like Character: attributes from the host, called as a function it suspends (the say statement waits).
struct Character : HostClass {
  std::vector<std::string> said;
  Character() { name = "Character"; }
  bool getattr(State& S, Value self, std::string_view attr, Value& out) override {
    if (attr == "name") {
      out = S.str(*static_cast<std::string*>(S.host_data(self)));
      return true;
    }
    return false;
  }
  bool setattr(State& S, Value self, std::string_view attr, Value v) override {
    if (attr == "name" && S.kind(v) == Kind::Str) {
      *static_cast<std::string*>(S.host_data(self)) = std::string(S.str_view(v));
      return true;
    }
    return false;
  }
  NRes call(State& S, Value self, const CallArgs& a) override {
    said.push_back(*static_cast<std::string*>(S.host_data(self)) + ": " + (a.npos ? S.to_str(a.pos[0]) : std::string()));
    return NRes::suspend();
  }
  void finalize(void* data) override { delete static_cast<std::string*>(data); }
};

static void test_host_objects() {
  Character cls;  // a host class outlives the State that holds objects of it
  State S;
  Host h;
  setup(S, h);
  S.set_global("e", S.host_object(&cls, new std::string("Eileen")));
  Value store = S.dict();
  S.dict_set(store, S.str("points"), Value::integer(3));
  S.register_module("store", store);
  const char* src = R"PY(
import store
e("Hello, " + e.name + "!")
e.name = "Lucy"
e("Points: %d" % store.points)
try:
    e.missing
except AttributeError as ex:
    err = str(ex)
)PY";
  Result r = S.exec(src, "<char>");
  int steps = 0;
  while (r.status == Result::Suspended && steps++ < 10) r = S.resume(r.task, Value());
  CHECK(r.status == Result::Done, "character program: %s", err_of(r).c_str());
  CHECK(cls.said.size() == 2 && cls.said[0] == "Eileen: Hello, Eileen!" && cls.said[1] == "Lucy: Points: 3", "said: %zu", cls.said.size());
  CHECK(repr_global(S, "err") == "\"'Character' object has no attribute 'missing'\"", "err: %s", repr_global(S, "err").c_str());
}

static void test_roots() {
  State S;
  Host h;
  setup(S, h);
  Ref kept(S, S.list({S.str("a"), Value::integer(1)}));
  Value g;
  {
    Result r = S.exec("closed = []\ndef gen():\n    try:\n        yield 1\n        yield 2\n    finally:\n        closed.append(1)\nit = gen()\nnext(it)\n", "<roots>");
    CHECK(r.ok(), "roots program: %s", err_of(r).c_str());
  }
  Ref held(S, S.get_global("it"));
  S.del_global("it");
  S.collect();
  CHECK(repr_global(S, "closed") == "[]", "a pinned generator is not closed");
  CHECK(S.repr(kept.get()) == "['a', 1]", "pinned list survives: %s", S.repr(kept.get()).c_str());
  held.set(Value());
  S.collect();
  CHECK(repr_global(S, "closed") == "[1]", "unpinned generator closed by the collection: %s", repr_global(S, "closed").c_str());
  CHECK(S.stats.finalized_gens >= 1 && S.stats.collections >= 2, "stats counted");
  // generational collection: churning short-lived objects triggers minor collections before any major,
  // and a dropped generator still finalizes once a major collection runs
  {
    State G;
    Result r = G.exec("def churn():\n    s = 0\n    for i in range(200):\n        x = [i, str(i)]\n        s += len(x)\n    return s\nprint(churn())\n", "<gen-gc>");
    CHECK(r.ok() && G.stats.minor_collections >= 1, "minor collections ran: %llu",
          static_cast<unsigned long long>(G.stats.minor_collections));
    State F;
    r = F.exec("log = []\nclass T:\n    def __enter__(self):\n        return self\n    def __exit__(self, *a):\n        log.append('closed')\ndef gen():\n    with T() as t:\n        yield 1\ng = gen()\nnext(g)\ndel g\n", "<gen-finalize>");
    CHECK(r.ok(), "generator dropped");
    F.collect();
    CHECK(F.stats.finalized_gens >= 1, "dropped generator finalized at major: %llu",
          static_cast<unsigned long long>(F.stats.finalized_gens));
  }
  // many allocations across collections, with values kept by the script only
  S.set_global("count", Value::integer(S.gc_stress ? 300 : 20000));
  Result r = S.exec("acc = []\nfor i in range(count):\n    acc.append(str(i) * 2)\nlast = acc[-1] == str(count - 1) * 2\n", "<churn>");
  CHECK(r.ok() && repr_global(S, "last") == "True", "churn: %s %s", err_of(r).c_str(), repr_global(S, "last").c_str());
  CHECK(S.stats.collections > 2, "allocation triggered collections");
  // quickening: an integer loop specializes its additions and comparisons
  std::uint64_t q0 = S.stats.quickened;
  r = S.exec("def run():\n    s = 0\n    for i in range(1000):\n        s = s + i\n    while s > 0:\n        s = s - 1000\nrun()\nrun()\n", "<quick>");
  CHECK(r.ok() && S.stats.quickened > q0, "quickened instructions: %llu", static_cast<unsigned long long>(S.stats.quickened - q0));
  // call feedback: one call site profiles a function, specializes, then re-profiles when the callee changes;
  // a site that only ever calls a native gives up to the generic form
  {
    State C;
    r = C.exec("def f(x):\n    return x + 1\ndef g(x):\n    return x * 2\ndef run():\n    fn = f\n    s = 0\n    for i in range(20):\n        if i == 10:\n            fn = g\n        s = fn(i)\n    return s\nrun()\nrun()\n", "<call-feedback>");
    CHECK(r.ok() && C.stats.feedback_records >= 3 && C.stats.reprofiles >= 1,
          "call feedback: records=%llu reprofiles=%llu", static_cast<unsigned long long>(C.stats.feedback_records),
          static_cast<unsigned long long>(C.stats.reprofiles));
    State N;
    r = N.exec("def run():\n    s = 0\n    for i in range(10):\n        s += len(str(i))\n    return s\nrun()\nrun()\n", "<native-feedback>");
    CHECK(r.ok() && N.stats.feedback_generic >= 1, "native call site gives up: feedback_generic=%llu",
          static_cast<unsigned long long>(N.stats.feedback_generic));
  }
  // Tier -1 profiling: per-instruction counts, sized to the code, hot loop body above the entry
  {
    State A;
    A.profile_counts = true;
    r = A.exec("def run():\n    s = 0\n    for i in range(10):\n        s += i\n    return s\nprint(run())\n", "<profile>");
    CHECK(r.ok(), "profile program: %s", err_of(r).c_str());
    auto counts = A.instruction_counts(A.get_global("run"));
    std::uint64_t mx = 0;
    for (std::uint64_t v : counts) mx = std::max(mx, v);
    CHECK(!counts.empty() && counts[0] == 1 && mx >= 10, "profile counts sized and hot: max=%llu",
          static_cast<unsigned long long>(mx));
    State B;
    r = B.exec("print(1)\n", "<profile-off>");
    CHECK(r.ok() && B.instruction_counts(Value()).empty(), "non-Func gives empty counts");
  }
  // attribute feedback: a cacheable str method profiles before quickening; a property-only site gives up
  {
    State A;
    r = A.exec("def run():\n    s = \"hello\"\n    t = 0\n    for i in range(20):\n        t += len(s.upper())\nrun()\n", "<attr-feedback>");
    CHECK(r.ok() && A.stats.feedback_records >= 2, "attribute feedback records: %llu",
          static_cast<unsigned long long>(A.stats.feedback_records));
    State P;
    r = P.exec("class C:\n    @property\n    def v(self):\n        return 1\nc = C()\nfor i in range(3):\n    print(c.v)\n", "<attr-property>");
    CHECK(r.ok() && P.stats.feedback_generic >= 1, "property site gives up: feedback_generic=%llu",
          static_cast<unsigned long long>(P.stats.feedback_generic));
  }
  // Tier 0/1: a code object records feedback only until its tier_warm-th entry, then promotes.
  {
    State A;
    r = A.exec("def f():\n    s = 0\n    for i in range(10):\n        s += i\n    return s\nf()\n", "<tier-once>");
    CHECK(r.ok() && A.stats.tier_promotions == 0 && A.stats.speculations_installed == 0 && A.stats.feedback_records > 0,
          "tier 0: promotions=%llu installed=%llu records=%llu", static_cast<unsigned long long>(A.stats.tier_promotions),
          static_cast<unsigned long long>(A.stats.speculations_installed), static_cast<unsigned long long>(A.stats.feedback_records));
    State B;
    r = B.exec("def f():\n    s = 0\n    for i in range(10):\n        s += i\n    return s\nf()\nf()\n", "<tier-twice>");
    CHECK(r.ok() && B.stats.tier_promotions >= 1 && B.stats.speculations_installed >= 1,
          "tier 1: promotions=%llu installed=%llu", static_cast<unsigned long long>(B.stats.tier_promotions),
          static_cast<unsigned long long>(B.stats.speculations_installed));
  }
  // feedback before speculation: one call site profiles ints, specializes, then re-profiles on floats
  {
    State F;
    // via an alias: a direct `add(...)` call would be inlined, and the re-profile would happen at two sites
    r = F.exec("def add(x, y):\n    return x + y\ng = add\ns = 0\nfor i in range(10):\n    s = g(i, 1)\ns = 0.0\nfor i in range(10):\n    s = g(i * 0.5, 1.0)\n", "<feedback>");
    CHECK(r.ok() && F.stats.feedback_records >= 3 && F.stats.speculations_installed >= 2 && F.stats.reprofiles >= 1,
          "feedback: records=%llu installed=%llu reprofiles=%llu", static_cast<unsigned long long>(F.stats.feedback_records),
          static_cast<unsigned long long>(F.stats.speculations_installed), static_cast<unsigned long long>(F.stats.reprofiles));
  }
}

static void test_sinks_and_limits() {
  State S;
  Host h;
  setup(S, h);
  std::string printed, warned;
  S.out = [&](std::string_view t) { printed += t; };
  S.err = [&](std::string_view t) { warned += t; };
  Result r = S.exec("print('a', 1, sep='-')\nprint([1.5, None], end='!')\n", "<print>");
  CHECK(r.ok() && printed == "a-1\n[1.5, None]!", "printed: %s", printed.c_str());
  // 64-bit ints widen to bigints on overflow (never a wrong number)
  r = S.eval("2 ** 63");
  CHECK(r.ok() && S.repr(r.value) == "9223372036854775808", "2**63: %s", S.repr(r.value).c_str());
  r = S.eval("9223372036854775807 + 1");
  CHECK(r.ok() && S.repr(r.value) == "9223372036854775808", "max+1: %s", S.repr(r.value).c_str());
  r = S.eval("-9223372036854775807 - 1 - 1");
  CHECK(r.ok() && S.repr(r.value) == "-9223372036854775809", "min-1: %s", S.repr(r.value).c_str());
  r = S.eval("-9223372036854775807 - 1");
  CHECK(r.ok() && S.repr(r.value) == "-9223372036854775808", "min int: %s", S.repr(r.value).c_str());
  // an exception in a finalizer is reported, not raised
  r = S.exec("def bad():\n    try:\n        yield 1\n    finally:\n        1 / 0\nb = bad()\nnext(b)\nb = None\nafter = 1\n", "<fin-err>");
  CHECK(r.ok() && repr_global(S, "after") == "1", "finalizer error does not stop the program: %s", err_of(r).c_str());
  CHECK(warned.find("Exception ignored in: <generator object bad>") != std::string::npos && warned.find("ZeroDivisionError") != std::string::npos,
        "warned: %s", warned.c_str());
  // the recursion limit is a frame count, not the C stack
  // (a shallower one under GC stress: every instruction there marks every frame)
  S.max_depth = 50000;
  S.set_global("depth", Value::integer(S.gc_stress ? 500 : 40000));
  r = S.exec("def down(n):\n    return 0 if n == 0 else 1 + down(n - 1)\ndeep = down(depth) == depth\n", "<deep>");
  CHECK(r.ok() && repr_global(S, "deep") == "True", "deep recursion on heap frames: %s", err_of(r).c_str());
}

// State::heap_limit: past it, Python gets a MemoryError (caught or not), and the heap is usable again once the values go.
static void test_memory_limit() {
  State S;
  Host h;
  setup(S, h);
  S.collect();
  std::size_t base = static_cast<std::size_t>(S.stats.heap_bytes);
  CHECK(base > 0, "the heap estimate counts the built-ins");
  // a step may pass the limit by what it makes (a dict doubling its table); the next safe point raises
  // under GC stress every safe point is a full collection: a smaller margin keeps it quick
  std::size_t room = S.gc_stress ? 256 * 1024 : 2 * 1024 * 1024;
  S.heap_limit = base + room;
  const char* growers[] = {
      "x = []\nwhile True:\n    x.append(len(x))\n",
      "x = {}\nwhile True:\n    x[len(x)] = 1\n",
      "x = ''\nwhile True:\n    x += 'ab' * 100\n",
      "x = []\nwhile True:\n    x.append(str(len(x)) * 3)\n",
      "x = [[i] for i in range(10**9)]\n",
  };
  for (const char* src : growers) {
    Result r = S.exec(src, "<grow>");
    CHECK(r.status == Result::Error && r.exc_type == "MemoryError", "%s-> %s", src, err_of(r).c_str());
    CHECK(S.stats.heap_bytes <= base + 2 * room + 512 * 1024, "%s stopped near the limit: %llu", src,
          static_cast<unsigned long long>(S.stats.heap_bytes - base));
    r = S.exec("x = None\n");
    S.collect();
    CHECK(r.ok() && S.stats.heap_bytes < base + room / 2, "%s: memory back after dropping it: %llu", src,
          static_cast<unsigned long long>(S.stats.heap_bytes - base));
  }
  // one request past the limit is refused before anything is allocated
  const char* big[] = {"'a' * 10**8", "[0] * 10**8", "list(range(10**8))", "'{:200000000}'.format(1)", "'x'.ljust(10**8)",
                       "'%*d' % (10**8, 1)", "','.join(['a' * 1000] * 100000)"};
  for (const char* src : big) {
    Result r = S.eval(src);
    CHECK(r.status == Result::Error && r.exc_type == "MemoryError", "%s -> %s", src, err_of(r).c_str());
  }
  // caught in Python: the handler runs and the program goes on
  Result r = S.exec(R"PY(
def fill():
    keep = []
    while True:
        keep.append([0] * 50)
try:
    fill()
except MemoryError as e:
    caught = type(e).__name__
after = sum(range(100))
)PY", "<caught>");
  CHECK(r.ok() && repr_global(S, "caught") == "'MemoryError'" && repr_global(S, "after") == "4950", "caught: %s %s",
        err_of(r).c_str(), repr_global(S, "caught").c_str());
  // garbage under the limit is collected, never an error
  S.set_global("n", Value::integer(S.gc_stress ? 300 : 100000));
  r = S.exec("for i in range(n):\n    t = [i] * 200\n    u = str(i) * 50\nok = True\n", "<churn>");
  CHECK(r.ok() && repr_global(S, "ok") == "True", "garbage under the limit: %s", err_of(r).c_str());
  CHECK(S.stats.memory_errors >= 5, "memory errors counted: %llu", static_cast<unsigned long long>(S.stats.memory_errors));
  // a suspended task holding the memory: abandoning it frees it
  S.heap_limit = 0;
  r = S.exec("def hold():\n    big = [0] * 100000\n    pause(len(big))\nhold()\n", "<hold>");
  CHECK(r.status == Result::Suspended, "hold suspends: %s", err_of(r).c_str());
  S.abandon(r.task);
  S.collect();
  CHECK(S.stats.heap_bytes < base + 100000, "abandoned task's memory freed: %llu", static_cast<unsigned long long>(S.stats.heap_bytes - base));
}

// The FNV-1a 64 checksum of an image's payload, to forge one after a mutation (nfcast_py_bytes.cpp: header of 20 bytes,
// the checksum at 12).
static void reseal(std::vector<std::uint8_t>& img) {
  std::uint64_t h = 0xcbf29ce484222325ull;
  for (std::size_t k = 20; k < img.size(); k++) {
    h ^= img[k];
    h *= 0x100000001b3ull;
  }
  for (int k = 0; k < 8; k++) img[12 + k] = static_cast<std::uint8_t>(h >> (8 * k));
}

// Bytecode images: compiled by one State, run (and suspended) in another; damaged or forged ones are refused, never run.
static void test_bytes() {
  const char* src = R"PY(
def gen(n):
    for i in range(n):
        try:
            yield pause(i) * 2
        finally:
            log.append(("fin", i))
log = []
class P:
    def __init__(self, x, *, scale=1.5):
        self.v = x * scale
    def __repr__(self):
        return f"P({self.v!r})"
total = sum(gen(3))
items = [P(k, scale=2) for k in (1, 2)] + [P(-0.0)]
s = {'a': 1, **{'b': 2}}
)PY";
  std::vector<std::uint8_t> img;
  {
    State C;
    Result err;
    img = C.compile_to_bytes(src, "<image>", &err);
    CHECK(!img.empty() && err.ok(), "compile_to_bytes: %s", err_of(err).c_str());
    std::vector<std::uint8_t> bad = C.compile_to_bytes("def f(:\n", "<bad>", &err);
    CHECK(bad.empty() && err.status == Result::Error && err.exc_type == "SyntaxError", "syntax error: %s", err_of(err).c_str());
  }
  {
    State S;
    Host h;
    setup(S, h);
    Result r = S.exec_bytes(img.data(), img.size());
    while (r.status == Result::Suspended) r = S.resume(r.task, Value::integer(10));
    CHECK(r.ok() && repr_global(S, "total") == "60" && repr_global(S, "items") == "[P(2), P(4), P(-0.0)]" &&
              repr_global(S, "s") == "{'a': 1, 'b': 2}" && repr_global(S, "log") == "[('fin', 0), ('fin', 1), ('fin', 2)]",
          "image ran: %s %s %s", err_of(r).c_str(), repr_global(S, "items").c_str(), repr_global(S, "log").c_str());
    CHECK(h.paused.size() == 3, "image suspended 3 times: %zu", h.paused.size());
    // the same image again in the same State
    r = S.exec_bytes(img.data(), img.size());
    while (r.status == Result::Suspended) r = S.resume(r.task, Value::integer(1));
    CHECK(r.ok() && repr_global(S, "total") == "6", "image ran twice: %s", err_of(r).c_str());
  }
  State S;
  Host h;
  setup(S, h);
  S.set_global("ran", Value::integer(0));
  auto refused = [&](const std::vector<std::uint8_t>& b) {
    Result r = S.exec_bytes(b.data(), b.size());
    return r.status == Result::Error && r.exc_type == "ValueError" && r.message.rfind("bad bytecode image: ", 0) == 0;
  };
  CHECK(refused({}), "empty image refused");
  std::vector<std::uint8_t> b = img;
  b[4]++;
  CHECK(refused(b), "another version refused");
  int flips = 0, cuts = 0;
  for (std::size_t k = 0; k < img.size(); k += (S.gc_stress ? 7 : 1)) {
    b = img;
    b[k] ^= static_cast<std::uint8_t>(1u << (k % 8));
    flips += refused(b);
    b.assign(img.begin(), img.begin() + k);
    cuts += refused(b);
  }
  std::size_t tried = (img.size() + (S.gc_stress ? 6 : 0)) / (S.gc_stress ? 7 : 1);
  CHECK(flips == static_cast<int>(tried) && cuts == static_cast<int>(tried), "every flipped bit and cut refused: %d %d of %zu", flips,
        cuts, tried);
  CHECK(repr_global(S, "total") == "<unset>", "nothing of a refused image ran");
  // forged: mutated, then resealed. The structural checks must hold without crashing (not run: an image is trusted once
  // well-formed); most mutations are refused.
  std::uint32_t seed = 12345;
  int forged = 0, refused_forged = 0;
  for (int k = 0; k < (S.gc_stress ? 200 : 20000); k++) {
    b = img;
    for (int m = 0; m < 1 + k % 3; m++) {
      seed = seed * 1103515245u + 12345u;
      std::size_t at = 20 + (seed >> 8) % (img.size() - 20);
      seed = seed * 1103515245u + 12345u;
      b[at] = static_cast<std::uint8_t>(seed >> 16);
    }
    reseal(b);
    forged++;
    Result r = S.check_bytes(b.data(), b.size());
    refused_forged += r.status == Result::Error;
  }
  CHECK(refused_forged > forged / 2, "forged images mostly refused: %d of %d", refused_forged, forged);
  S.collect();
  CHECK(S.check_bytes(img.data(), img.size()).ok(), "the intact image checks");
}

int main() {
  test_resume();
  test_throw_and_abandon();
  test_nested_refusal();
  test_host_objects();
  test_roots();
  test_sinks_and_limits();
  test_memory_limit();
  test_bytes();
  if (failures) {
    fprintf(stderr, "%d of %d host checks failed\n", failures, checks);
    return 1;
  }
  printf("%d host checks passed\n", checks);
  return 0;
}
