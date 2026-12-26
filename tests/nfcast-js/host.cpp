// nfcast-js through its host API (tests/nfcast-js/run.sh): natives and their errors, values in both directions, calls from
// the host into JavaScript and from a native back into JavaScript, host objects (trace, finalize), pinned values across
// collections, the limits. NFCAST_JS_GC_STRESS=1 collects at every safe point.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "nfcast_js.hpp"

using namespace nfcast::js;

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

static void setup(State& S) {
  const char* stress = getenv("NFCAST_JS_GC_STRESS");
  S.gc_stress = stress && *stress == '1';
}

static std::string show(State& S, const Result& r) {
  if (!r.ok()) return "!" + r.exc_type + ": " + r.message;
  std::string s;
  return S.to_string(r.value, &s) ? s : "<unprintable>";
}

static std::string run(State& S, const char* src) { return show(S, S.exec(src, "host.js")); }

// SCRIPT_CACHE: a source run again is not compiled again, and nothing but the time it takes may show it.
static void test_repeated_scripts() {
  State S;
  setup(S);
  for (int i = 0; i < 3; i++) {
    CHECK(run(S, "n = typeof n === 'undefined' ? 1 : n + 1") == std::to_string(i + 1), "runs each time");
    CHECK(run(S, "/a/g.lastIndex += 1") == "1", "a new RegExp each time");
    CHECK(run(S, "made = typeof made === 'undefined' ? [] : made; made.push(function () {}); made[made.length - 1] !== made[made.length - 2]") == "true", "a new closure");
    CHECK(run(S, "strs = typeof strs === 'undefined' ? [] : strs; strs.push((function (t) { return t })`x`); strs[strs.length - 1] !== strs[strs.length - 2]") == "true",
          "a new strings array");
    CHECK(run(S, "K0 = typeof K1 === 'undefined' ? null : K1; K1 = class { #p = 1; static has(o) { return #p in o } }; K0 && K0.has(new K1)") == (i ? "false" : "null"),
          "a private name of its own");
    CHECK(run(S, "(0, eval)('var fromEval = 1; fromEval')") == "1", "indirect eval");
    CHECK(run(S, "var fromEval = 1; fromEval") == "1", "the same text as a script");
    CHECK(run(S, i ? "delete globalThis.once" : "globalThis.once = 1") == (i ? "true" : "1") && run(S, "typeof once") == (i ? "undefined" : "number"), "a global that went away");
  }
  CHECK(run(S, "let single = 1; single") == "1", "let");
  CHECK(run(S, "let single = 1; single").rfind("!SyntaxError", 0) == 0, "let twice: %s", run(S, "let single = 1; single").c_str());
  Result a = S.exec("null.x", "one.js"), b = S.exec("null.x", "two.js");
  CHECK(a.stack.find("one.js") != std::string::npos && b.stack.find("two.js") != std::string::npos, "each file's name: %s %s", a.stack.c_str(), b.stack.c_str());
  CHECK(S.exec("1 +").parse_error && S.exec("1 +").parse_error, "a syntax error twice");
  // another realm runs the text against its own globals
  CHECK(run(S, "where = 'first'; where") == "first" && run(S, "typeof where") == "string", "the first realm");
  int other = S.create_realm(), was = S.enter_realm(other);
  CHECK(run(S, "typeof where") == "undefined", "the other realm: %s", run(S, "typeof where").c_str());
  S.enter_realm(was);
  CHECK(run(S, "typeof where") == "string", "back in the first");
  // more texts than are kept, with collections in between
  for (int round = 0; round < 2; round++)
    for (int i = 0; i < 200; i++) {
      std::string src = "(function () { return [" + std::to_string(i) + "].map(function (x) { return x + 1 })[0] })()";
      CHECK(run(S, src.c_str()) == std::to_string(i + 1), "text %d", i);
      if (i % 50 == 0) S.collect();
    }
}

static void test_values() {
  State S;
  setup(S);
  CHECK(run(S, "1 + 2") == "3", "completion value: %s", run(S, "1 + 2").c_str());
  CHECK(run(S, "var x = 5; x * 2; if (x) { 'last' }") == "last", "completion of a block");
  CHECK(run(S, "var onlyDecl = 1;") == "undefined", "a declaration has no value");
  CHECK(run(S, "x") == "5", "globals persist between scripts");
  CHECK(S.kind(S.get_global("x")) == Kind::Number && S.get_global("x").n == 5, "get_global");
  CHECK(S.get_global("nope").is_undefined(), "an unset global");
  S.set_global("fromHost", S.str("h\xc3\xa9llo \xf0\x9f\x98\x80"));
  CHECK(run(S, "fromHost.length") == "8", "UTF-8 in, UTF-16 length: %s", run(S, "fromHost.length").c_str());
  CHECK(S.str_utf8(S.get_global("fromHost")) == "h\xc3\xa9llo \xf0\x9f\x98\x80", "UTF-8 round trip");
  Value obj = S.object();
  int pin = S.pin(obj);
  CHECK(S.set(obj, "n", Value::number(7)) && S.set(obj, "0", S.str("zero")) && S.set_index(obj, 1, Value::boolean(true)), "set");
  S.set_global("obj", obj);
  CHECK(run(S, "JSON.stringify(obj)") == "{\"0\":\"zero\",\"1\":true,\"n\":7}", "host-made object: %s", run(S, "JSON.stringify(obj)").c_str());
  Value v;
  CHECK(S.get(S.pinned(pin), "n", &v) && v.n == 7, "get");
  CHECK(S.get_index(S.pinned(pin), 1, &v) && v.is_bool() && v.b, "get_index");
  // elements by the host: of an array (one there, the next one, one past a gap, a setter in the way) and of a typed array
  Value arr;
  CHECK(run(S, "var arr = [1, 2], bytes = new Uint8ClampedArray(2), froze = Object.freeze([1]); 0") == "0", "arrays for set_index");
  arr = S.get_global("arr");
  CHECK(S.set_index(arr, 0, Value::number(9)) && S.set_index(arr, 2, S.str("three")) && S.set_index(arr, 5, Value::number(6)), "set_index of an array");
  CHECK(run(S, "JSON.stringify(arr) + (4 in arr)") == "[9,2,\"three\",null,null,6]false", "the array: %s", run(S, "JSON.stringify(arr) + (4 in arr)").c_str());
  CHECK(S.get_index(arr, 5, &v) && v.n == 6 && S.get_index(arr, 4, &v) && v.is_undefined() && S.get_index(arr, 99, &v) && v.is_undefined(), "get_index of an array");
  arr = S.get_global("bytes");
  CHECK(S.set_index(arr, 0, Value::number(300)) && S.set_index(arr, 1, S.str("7")) && S.set_index(arr, 2, Value::number(1)) && run(S, "bytes.join()") == "255,7", "set_index of a typed array");
  CHECK(S.get_index(arr, 0, &v) && v.n == 255 && S.get_index(arr, 2, &v) && v.is_undefined(), "get_index of a typed array");
  S.set_index(S.get_global("froze"), 0, Value::number(2));
  S.set_index(S.get_global("froze"), 1, Value::number(2));
  CHECK(run(S, "froze.join()") == "1", "set_index of a frozen array");
  CHECK(S.get(S.pinned(pin), "missing", &v) && v.is_undefined(), "a missing property is undefined");
  std::vector<std::string> keys = S.keys(S.pinned(pin));
  CHECK(keys.size() == 3 && keys[0] == "0" && keys[2] == "n", "keys");
  S.unpin(pin);
  S.set_global("arr", S.array({Value::number(1), S.str("two"), Value::null()}));
  CHECK(run(S, "arr.length + ':' + arr.join()") == "3:1,two,", "host-made array");
  CHECK(S.kind(S.get_global("arr")) == Kind::Array && S.length(S.get_global("arr")) == 3, "kind and length");
  Result r = S.exec("({ get boom() { throw new RangeError('getter') }, toString() { return 'custom' }, valueOf() { return 42 } })");
  Ref ref(S, r.value);
  CHECK(!S.get(ref.get(), "boom", &v), "a throwing getter");
  Result e = S.take_error();
  CHECK(e.status == Result::Error && e.exc_type == "RangeError" && e.message == "getter", "take_error: %s: %s", e.exc_type.c_str(), e.message.c_str());
  CHECK(S.take_error().ok(), "take_error clears");
  std::string s;
  double d;
  CHECK(S.to_string(ref.get(), &s) && s == "custom", "to_string runs toString");
  CHECK(S.to_number(ref.get(), &d) && d == 42, "to_number runs valueOf");
  CHECK(S.truthy(ref.get()) && !S.truthy(S.str("")) && S.strict_equal(S.str("a"), S.str("a")), "truthy, strict_equal");
  CHECK(!S.get(Value::null(), "x", &v) && S.take_error().exc_type == "TypeError", "a property of null");
}

struct Counter {
  int calls = 0;
};

static NRes add_fn(State& S, const CallArgs& a, void* data) {
  static_cast<Counter*>(data)->calls++;
  double x, y;
  if (!S.to_number(a[0], &x) || !S.to_number(a[1], &y)) return NRes::err();
  return NRes::ret(Value::number(x + y));
}

static NRes fail_fn(State& S, const CallArgs& a, void*) { return S.error("RangeError", "from native " + std::to_string(a.argc)); }

static NRes raise_fn(State& S, const CallArgs& a, void*) { return S.raise(a[0]); }

static NRes this_fn(State& S, const CallArgs& a, void*) {
  Value v;
  if (!S.get(a.this_val, "tag", &v)) return NRes::err();
  return NRes::ret(v);
}

// Calls its first argument with the rest, twice, and returns both results: JavaScript run from inside a native.
static NRes twice_fn(State& S, const CallArgs& a, void*) {
  std::vector<Value> args(a.argv + (a.argc ? 1 : 0), a.argv + a.argc);
  Result r1 = S.call(a[0], Value(), args);
  if (!r1.ok()) return S.raise(r1.value);
  Ref keep(S, r1.value);
  Result r2 = S.call(a[0], Value(), args);
  if (!r2.ok()) return S.raise(r2.value);
  return NRes::ret(S.array({keep.get(), r2.value}));
}

static NRes ctor_fn(State& S, const CallArgs& a, void*) {
  if (!a.is_construct()) return S.error("TypeError", "Thing needs new");
  Value o = S.object();
  S.set(o, "made", a[0]);
  return NRes::ret(o);
}

static void test_natives() {
  State S;
  setup(S);
  Counter c;
  S.set_global("add", S.native("add", add_fn, &c, 2));
  S.set_global("fail", S.native("fail", fail_fn));
  S.set_global("raise", S.native("raise", raise_fn));
  S.set_global("twice", S.native("twice", twice_fn));
  S.set_global("Thing", S.native("Thing", ctor_fn));
  CHECK(run(S, "add(2, 3) + add('4', 1)") == "10" && c.calls == 2, "a native: %s", run(S, "add(2, 3)").c_str());
  CHECK(run(S, "add.name + add.length + typeof add") == "add2function", "a native's properties");
  CHECK(run(S, "[1, 2, 3].map(x => add(x, 10)).join()") == "11,12,13", "a native called from a callback");
  CHECK(run(S, "add({ valueOf() { throw new Error('conv') } }, 1)") == "!Error: conv", "a conversion that throws");
  CHECK(run(S, "try { fail(1, 2) } catch (e) { e.name + '/' + e.message + '/' + (e instanceof RangeError) }") == "RangeError/from native 2/true", "a native's error is catchable");
  CHECK(run(S, "fail()") == "!RangeError: from native 0", "a native's error reaches the host");
  CHECK(run(S, "try { raise({ code: 7 }) } catch (e) { e.code }") == "7", "raise a value");
  CHECK(run(S, "raise('plain')") == "!: plain", "a thrown string: %s", run(S, "raise('plain')").c_str());
  Value o = S.object();
  S.set(o, "tag", S.str("T"));
  S.set(o, "who", S.native("who", this_fn));
  S.set_global("host", o);
  CHECK(run(S, "host.who() + host.who.call({ tag: 'U' })") == "TU", "this in a native");
  CHECK(run(S, "var n = 0; twice((a, b) => ++n * a + b, 10, 1).join()") == "11,21", "JavaScript from a native: %s", run(S, "twice(x => x, 1).join()").c_str());
  CHECK(run(S, "try { twice(() => { throw new TypeError('inner') }) } catch (e) { e.message }") == "inner", "an error through a native");
  CHECK(run(S, "twice(() => twice(() => twice(() => 'deep')[0])[1])[0]") == "deep", "nested natives");
  CHECK(run(S, "new Thing(5).made + '/' + (function () { try { Thing() } catch (e) { return e.message } })()") == "5/Thing needs new", "a native constructor");
  CHECK(run(S, "class Sub extends Thing { constructor() { super('s'); this.sub = true } } var t = new Sub(); t.made + t.sub") == "strue", "a native superclass");
  // The host calls JavaScript.
  run(S, "function greet(name, n) { return 'hi ' + name + (n || '') + (this && this.suffix || '') } function Pt(x) { this.x = x } Pt.prototype.dbl = function () { return this.x * 2 }");
  Ref greet(S, S.get_global("greet"));
  Result r = S.call(greet.get(), Value(), {S.str("bob"), Value::number(2)});
  CHECK(show(S, r) == "hi bob2", "call: %s", show(S, r).c_str());
  Value self = S.object();
  S.set(self, "suffix", S.str("!"));
  CHECK(show(S, S.call(greet.get(), self, {S.str("al")})) == "hi al!", "call with this");
  Result made = S.construct(S.get_global("Pt"), {Value::number(21)});
  Ref pt(S, made.value);
  Value dbl;
  CHECK(made.ok() && S.get(pt.get(), "dbl", &dbl), "construct");
  CHECK(show(S, S.call(dbl, pt.get(), {})) == "42", "a method of a constructed object");
  CHECK(show(S, S.call(Value::number(1), Value(), {})) == "!TypeError: 1 is not a function", "calling a non-function");
  Result bad = S.exec("function f() { g() }\nfunction g() { null.x }\nf()", "trace.js");
  CHECK(bad.exc_type == "TypeError" && bad.stack.find("at g (trace.js:2)") != std::string::npos && bad.stack.find("at f (trace.js:1)") != std::string::npos,
        "the stack of an error: %s", bad.stack.c_str());
  Result syn = S.exec("var a = ;", "syn.js");
  CHECK(syn.exc_type == "SyntaxError" && syn.message.find("syn.js:1") != std::string::npos, "a syntax error: %s", syn.message.c_str());
  CHECK(run(S, "x = `unterminated") == "!SyntaxError: Unterminated template literal (host.js:1)", "a lexer error");
  CHECK(run(S, "'<hp:50> <mp:8>'.replace(/<(\\w+):(\\d+)>/g, (m, k, v) => k + '=' + v * 2)") == "hp=100 mp=16", "a regular expression");
  CHECK(run(S, "/(/").find("!SyntaxError: Invalid regular expression") == 0, "an invalid regular expression literal");
  // Buffers: the host makes one, JavaScript fills a view of it, the host reads the bytes.
  const unsigned char seed[4] = {1, 2, 3, 4};
  S.set_global("hostBuf", S.array_buffer(seed, 4));
  CHECK(run(S, "var view = new Uint16Array(hostBuf); view[1] = 0x0605; var f32 = new Float32Array(2); f32[1] = 1.5; new Uint8Array(hostBuf).join()") == "1,2,5,6", "a host buffer in JavaScript");
  std::size_t size = 0;
  int bpe = 0;
  std::uint8_t* bytes = S.buffer_bytes(S.get_global("hostBuf"), &size);
  CHECK(bytes && size == 4 && bytes[2] == 5 && bytes[3] == 6, "buffer_bytes of an ArrayBuffer");
  bytes = S.buffer_bytes(S.get_global("f32"), &size, &bpe);
  float second = 0;
  if (bytes && size == 8) memcpy(&second, bytes + 4, 4);
  CHECK(bpe == 4 && second == 1.5f, "buffer_bytes of a typed array (%d, %g)", bpe, second);
  CHECK(S.buffer_bytes(S.object(), &size) == nullptr && size == 0, "buffer_bytes of other values");
  CHECK(run(S, "import x from 'y'").find("!SyntaxError: Cannot use import statement outside a module") == 0, "an import in a script");
  CHECK(run(S, "String(2n ** 64n - 1n)") == "18446744073709551615", "a BigInt");
  // jobs_on_return off: a promise job waits for run_jobs (the host pumps them, as QuickJS's hosts do)
  S.jobs_on_return = false;
  CHECK(run(S, "var late = 'no'; Promise.resolve().then(function () { late = 'yes' }); late") == "no" && run(S, "late") == "no", "jobs wait for the host");
  S.run_jobs();
  CHECK(run(S, "late") == "yes", "run_jobs runs them");
  S.jobs_on_return = true;
  CHECK(run(S, "function* g() { yield 1; yield* [2, 3] } [...g()].join()") == "1,2,3", "a generator");
  // Promise jobs run before exec returns; a native is called from one.
  CHECK(run(S, "var seen = []; async function f(x) { seen.push(await add(x, 1)); return 'done' } f(1).then(v => seen.push(v)); seen.push('sync'); seen.join()") == "sync",
        "an async function returns before its await");
  CHECK(run(S, "seen.join()") == "sync,2,done", "the jobs ran: %s", run(S, "seen.join()").c_str());
  CHECK(run(S, "var got = []; async function* ag() { yield 1; yield 2 } (async () => { for await (const v of ag()) got.push(v) })(); got.join()") == "", "an async generator");
  CHECK(run(S, "got.join()") == "1,2", "for await ran in the jobs: %s", run(S, "got.join()").c_str());
}

struct Res {
  int* finalized;
  std::vector<int> pins;  // not used: values are kept through trace
  Value kept;
};

struct ResClass : HostClass {
  ResClass() { name = "Res"; }
  void trace(State& S, void* data) override { S.mark(static_cast<Res*>(data)->kept); }
  void finalize(void* data) override {
    Res* r = static_cast<Res*>(data);
    ++*r->finalized;
    delete r;
  }
};

static void test_host_objects() {
  static ResClass cls;
  int finalized = 0;
  {
    State S;
    setup(S);
    Res* r = new Res{&finalized, {}, Value()};
    Value h = S.host_object(&cls, r);
    r->kept = S.str("kept by the host data");
    S.set(h, "label", S.str("L"));
    S.set_global("res", h);
    CHECK(S.host_data(S.get_global("res")) == r && S.host_class(S.get_global("res")) == &cls, "host_data");
    CHECK(S.host_data(S.object()) == nullptr && S.host_data(Value::number(1)) == nullptr, "host_data of other values");
    CHECK(run(S, "res.label + typeof res + Object.keys(res).length") == "Lobject1", "a host object has properties");
    S.collect();
    CHECK(S.str_utf8(r->kept) == "kept by the host data" && finalized == 0, "trace keeps the host data's values");
    Res* gone = new Res{&finalized, {}, Value()};
    S.set_global("temp", S.host_object(&cls, gone));
    run(S, "temp = null");
    S.collect();
    CHECK(finalized == 1, "an unreachable host object is finalized (%d)", finalized);
    // Pinned values survive collections; unpinned garbage is freed.
    Ref keep(S, S.exec("({ big: new Array(1000).fill('x').join('') })").value);
    run(S, "var junk = []; for (var i = 0; i < 2000; i++) junk.push({ i, s: 'n' + i }); junk = null");
    std::uint64_t before = S.stats.frees;
    S.collect();
    Value big;
    CHECK(S.get(keep.get(), "big", &big) && S.length(big) == 1000, "a pinned value after a collection");
    CHECK(S.gc_stress || S.stats.frees > before + 2000, "garbage is freed (%llu)", static_cast<unsigned long long>(S.stats.frees - before));
    Ref copy = keep;
    keep = Ref();
    S.collect();
    CHECK(S.get(copy.get(), "big", &big) && S.length(big) == 1000, "a copied Ref pins too");
  }
  CHECK(finalized == 2, "the State finalizes what is left (%d)", finalized);
}

static void test_limits() {
  State S;
  setup(S);
  S.max_depth = 200;
  CHECK(run(S, "function d(n) { return n ? 1 + d(n - 1) : 0 } d(150)") == "150", "recursion under the limit");
  CHECK(run(S, "d(1000)") == "!RangeError: Maximum call stack size exceeded", "recursion past the limit");
  CHECK(run(S, "var caught = 0; function inf() { inf() } try { inf() } catch (e) { caught = e instanceof RangeError } String(caught) + d(10)") == "true10", "the State works after an overflow");
  std::string printed;
  S.out = [&](std::string_view s) { printed += s; };
  S.err = [&](std::string_view s) { printed += "E:" + std::string(s); };
  run(S, "console.log('a', 1, [1, 'x'], { k: null }); console.error('bad'); print(true)");
  CHECK(printed == "a 1 [ 1, 'x' ] { k: null }\nE:bad\ntrue\n", "console sinks: %s", printed.c_str());
  // Many objects with the collector running on its own.
  CHECK(run(S, "var total = 0; for (var i = 0; i < 30000; i++) { var o = { a: [i, i + 1], s: 'v' + i }; total += o.a[1] - o.a[0] } total") == "30000", "allocation in a loop");
  CHECK(S.gc_stress || S.stats.collections > 0, "the collector ran by itself");
}

static void test_realms() {
  State S;
  setup(S);
  run(S, "var here = 1; function outer(f) { return f() && [] instanceof Array && here }");
  Value outer = S.get_global("outer");
  int pin = S.pin(outer), other = S.create_realm();
  CHECK(run(S, "here") == "1", "making a realm does not enter it");
  int before = S.enter_realm(other);
  S.set_global("outer", outer);
  CHECK(run(S, "typeof here") == "undefined", "a realm has its own globals");
  CHECK(run(S, "outer(() => [] instanceof Array) + '' + (outer instanceof Function)") == "1false", "functions run in the realm they were made in");
  CHECK(run(S, "null.x").compare(0, 10, "!TypeError") == 0, "errors in it");
  CHECK(S.enter_realm(before) == other, "enter_realm gives the realm it leaves");
  CHECK(run(S, "here + typeof add") == "1undefined", "back in the first");
  S.unpin(pin);
}

static void test_embedding() {
  State S;
  setup(S);
  Ref o(S, S.object());
  run(S, "Object.defineProperty(Object.prototype, 'trap', { set() { throw 1 }, configurable: true })");
  CHECK(S.define(o.get(), "__proto__", Value::number(1)) && S.define(o.get(), "trap", Value::number(2), false) && S.keys(o.get()).size() == 1, "define makes own properties");
  S.set_global("o", o.get());
  CHECK(run(S, "delete Object.prototype.trap; o.trap + JSON.stringify(o)") == "2{\"__proto__\":1}", "and they are there");
  CHECK(run(S, "class P {}; var kinds = [{}, Object.create(null), new P, new Map, new Proxy({}, {}), [], P]; 1") == "1", "kinds");
  std::string plain;
  Value kinds = S.get_global("kinds"), v;
  for (int i = 0; i < 7; i++) plain += S.get_index(kinds, i, &v) && S.plain_object(v) ? '1' : '0';
  CHECK(plain == "1100000", "plain_object: %s", plain.c_str());
  Result a = S.exec("1 +"), b = S.exec("new Function('1 +')");
  CHECK(!a.ok() && a.parse_error && !b.ok() && !b.parse_error && b.exc_type == "SyntaxError", "parse_error");
  std::string jobs;
  S.job_error = [&](const Result& r) { jobs += r.exc_type + ";"; };
  run(S, "queueMicrotask(() => { null.x }); queueMicrotask(() => { throw new RangeError }); 1");
  CHECK(jobs == "TypeError;RangeError;", "job_error: %s", jobs.c_str());
  HostClass cls;
  S.set_global("h", S.host_object(&cls, nullptr, o.get()));
  CHECK(run(S, "Object.getPrototypeOf(h) === o") == "true", "host_object's prototype");
}

int main() {
  test_values();
  test_repeated_scripts();
  test_natives();
  test_host_objects();
  test_limits();
  test_realms();
  test_embedding();
  if (failures) {
    printf("%d of %d checks failed\n", failures, checks);
    return 1;
  }
  printf("%d checks\n", checks);
  return 0;
}
