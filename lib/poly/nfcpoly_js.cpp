// nfcpoly JavaScript backend: nfcast-js (lib/ast/js, docs/notes/nfcast-js.md), built from source with the host. See
// docs/notes/poly.md.
//
// nfcast-js reports errors through return values, never by unwinding, so a C++ exception must not cross its frames and none
// does: the trampolines catch what bound code throws and throw a JavaScript exception instead. A host exception that enters a
// script travels in an NfcPoly::HostError object, in a private field holding a host object with the std::exception_ptr.
//
// Numbers: JavaScript has one number type. A number is an integer for the host when it is a whole value within the safe
// integer range (|n| <= 2^53 - 1, and not -0); BigInts that fit 64 bits are integers too. The other direction: an integer
// that is not a safe integer becomes a BigInt, so a C++ long long survives the round trip.
//
// One State per Context. Its collector runs only while JavaScript runs, so a js::Value in a C++ local needs a Ref exactly
// when a call into the State that may run JavaScript lies between its making and its last use.
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>

#include "nfcpoly_js.hpp"
#include "nfcpoly_lang.hpp"

namespace nfcpoly {
namespace detail {

namespace {

namespace js = nfcast::js;
struct JsLang;

// The C stack a script may take through bound functions that evaluate again. A build with larger frames (Path B's QBE gives
// every spilled value a slot of its own; the sanitizers) needs more for the same nesting.
#ifndef NFCPOLY_JS_STACK_SIZE
#define NFCPOLY_JS_STACK_SIZE (1024 * 1024)
#endif

struct JsObj {  // the data of a bound class instance
  ClassInfo* ci;
  void* p;
  Owned* own;
};

struct ObjClass : js::HostClass {
  ObjClass() { name = "NfcPolyObject"; }
  void finalize(void* data) override {
    JsObj* o = static_cast<JsObj*>(data);
    if (o->own) owned_unref(o->own);
    delete o;
  }
} obj_class;

struct ExcClass : js::HostClass {  // the holder of a std::exception_ptr
  ExcClass() { name = "NfcPolyHostException"; }
  void finalize(void* data) override { delete static_cast<std::exception_ptr*>(data); }
} exc_class;

struct JHandle : Handle {
  js::State* S;  // null once orphaned
  int slot;
  JHandle(Lang* l, Impl* i, js::State* s, js::Value v) : Handle(l, i), S(s), slot(s->pin(v)) {}
  ~JHandle() override {
    if (lang && S) S->unpin(slot);
  }
  void orphan() override { S = nullptr; }  // the State frees every value when it closes
  js::Value get() const { return S->pinned(slot); }
};

struct Bound {  // what a bound function, method or accessor needs when JavaScript calls it
  JsLang* lang;
  Callable* c;
  ClassInfo* ci;     // a constructor: the class
  std::string name;  // the variable of a read-only setter
};

struct JsClass {
  js::Ref ctor;
  js::Ref proto;
};

struct Pending {  // what a trampoline raises once the C++ handlers have finished
  enum Kind { None, Existing, TypeErr, Plain, Host } kind = None;
  std::string msg;
  std::exception_ptr host;
};

bool valid_utf8(const std::string& s) {
  std::size_t i = 0, n = s.size();
  while (i < n) {
    unsigned char c = static_cast<unsigned char>(s[i]);
    std::size_t len;
    unsigned long cp;
    if (c < 0x80) {
      ++i;
      continue;
    } else if (c >= 0xc2 && c <= 0xdf) {
      len = 2;
      cp = c & 0x1f;
    } else if (c >= 0xe0 && c <= 0xef) {
      len = 3;
      cp = c & 0x0f;
    } else if (c >= 0xf0 && c <= 0xf4) {
      len = 4;
      cp = c & 0x07;
    } else {
      return false;
    }
    if (i + len > n) return false;
    for (std::size_t k = 1; k < len; ++k) {
      unsigned char d = static_cast<unsigned char>(s[i + k]);
      if ((d & 0xc0) != 0x80) return false;
      cp = (cp << 6) | (d & 0x3f);
    }
    if ((len == 3 && cp < 0x800) || (len == 4 && cp < 0x10000) || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff))
      return false;
    i += len;
  }
  return true;
}

// Text for a message: invalid bytes become '?', so that a bytes-like exception message cannot make the error itself fail.
std::string sanitized(const std::string& s) {
  if (valid_utf8(s)) return s;
  std::string out;
  for (char c : s) out += (static_cast<unsigned char>(c) < 0x80 ? c : '?');
  return out;
}

js::NRes fn_tramp(js::State& S, const js::CallArgs& a, void* data);
js::NRes ctor_tramp(js::State& S, const js::CallArgs& a, void* data);
js::NRes readonly_tramp(js::State& S, const js::CallArgs& a, void* data);
js::NRes tostring_tramp(js::State& S, const js::CallArgs& a, void* data);

// The helpers hold the built-ins they use, so that a script that replaces those does not reach them. nfcast-js's console and
// the like are taken away: a script gets the language and what the host binds. Atomics.wait would answer without waiting
// (there is one thread), so it is refused, as an agent that cannot block refuses it.
const char* const kBootstrap = R"JS((function () {
  const {defineProperty} = Object, {stringify} = JSON, Str = String, Big = BigInt, {apply} = Reflect, Buf = Uint8Array, TE = TypeError;
  const tag = Object.getOwnPropertyDescriptor(Object.getPrototypeOf(Uint8Array.prototype), Symbol.toStringTag).get;
  class HostError extends Error {
    #host;
    constructor(message, host) { super(message); this.#host = host; }
    static of(e) { return #host in e ? e.#host : undefined; }
  }
  const hostOf = HostError.of;
  delete HostError.of;
  defineProperty(HostError.prototype, 'name', {value: 'NfcPoly::HostError', writable: true, configurable: true});
  defineProperty(HostError, 'name', {value: 'NfcPoly::HostError', configurable: true});
  for (const n of ['console', 'print', 'setTimeout', 'clearTimeout', 'setInterval', 'clearInterval']) delete globalThis[n];
  defineProperty(Atomics, 'wait', {value: function wait() { throw new TE('Atomics.wait cannot block this thread'); }, writable: true, configurable: true});
  return {
    HostError, hostOf,
    text(v) { try { return Str(v); } catch { return undefined; } },
    json(v) { try { return stringify(v); } catch { return undefined; } },
    big: (s) => Big(s),
    isBytes: (v) => apply(tag, v, []) === 'Uint8Array',
    bytes: (b) => new Buf(b),
    accessor(o, k, get, set, enumerable) { defineProperty(o, k, {get, set, enumerable, configurable: true}); },
    cls(ctor, proto) {
      defineProperty(ctor, 'prototype', {value: proto, writable: false, enumerable: false, configurable: false});
      defineProperty(proto, 'constructor', {value: ctor, writable: true, enumerable: false, configurable: true});
    },
  };
})())JS";

// ---- the language --------------------------------------------------------------------------------------------------
struct JsLang : Lang {
  std::unique_ptr<js::State> state;
  js::State& S;
  js::Ref helpers;
  js::Ref last_exc;  // the script error last handed to the host
  std::map<ClassInfo*, JsClass> classes;
  std::vector<std::unique_ptr<Bound>> bounds;
  int depth = 0;  // nesting of calls from the host into the interpreter
  std::exception_ptr job_failure;  // the first error of the jobs that run_jobs runs

  explicit JsLang(Impl* i) : Lang(i), state(new js::State), S(*state) {
    S.jobs_on_return = false;       // see run_jobs
    S.max_c_stack = NFCPOLY_JS_STACK_SIZE;
    js::Result r = S.exec(kBootstrap, "nfcpoly-bootstrap");
    if (!r.ok()) throw Error("nfcpoly: the JavaScript bootstrap failed: " + r.message);
    helpers = js::Ref(S, r.value);
    last_exc = js::Ref(S, js::Value());
    S.job_error = [this](const js::Result& e) {
      if (job_failure) return;
      try {
        throw_error(e);
      } catch (...) {
        job_failure = std::current_exception();
      }
    };
  }
  const char* name() const override { return "js"; }

  struct Entry {
    JsLang* l;
    explicit Entry(JsLang* x) : l(x) { ++l->depth; }
    ~Entry() { --l->depth; }
  };

  void drop_error() { S.take_error(); }

  // Calls a function of the bootstrap. The arguments are the caller's to root when it needs them afterwards.
  js::Value help(const char* fn, const std::vector<js::Value>& args) {
    js::Value f;
    if (!S.get(helpers.get(), fn, &f)) throw_error(S.take_error());
    js::Result r = S.call(f, js::Value(), args);
    if (!r.ok()) throw_error(r);
    return r.value;
  }

  // ---- values ----
  Var handle_of(js::Value v) { return Var::script(new JHandle(this, impl, &S, v)); }

  static Var number_var(double d) {
    if (d == std::floor(d) && std::fabs(d) <= 9007199254740991.0 && !(d == 0 && 1.0 / d < 0))
      return Var::integer(static_cast<long long>(d));
    return Var::real(d);
  }

  bool big_int(js::Value v, long long& out) {  // false when it does not fit 64 bits
    std::string digits;
    if (!S.to_string(v, &digits)) throw_error(S.take_error());
    errno = 0;
    out = std::strtoll(digits.c_str(), nullptr, 10);
    return errno == 0;
  }

  Var decode(js::Value v) {  // shallow; runs no JavaScript
    Var r;
    long long i = 0;
    if (v.is_nullish()) {
    } else if (v.is_bool()) {
      r = Var::boolean(v.b);
    } else if (v.is_number()) {
      r = number_var(v.n);
    } else if (v.t == js::T_BIGINT) {
      if (big_int(v, i)) r = Var::integer(i);
      else r = handle_of(v);
    } else if (v.is_string()) {
      std::string text = S.str_utf8(v);
      // A string with a lone surrogate has no UTF-8 form (it is written as the invalid bytes ED A0..BF xx): it stays in
      // JavaScript.
      if (valid_utf8(text)) r = Var::string(std::move(text));
      else r = handle_of(v);
    } else if (S.host_class(v) == &obj_class) {
      JsObj* o = static_cast<JsObj*>(S.host_data(v));
      r = Var::object(o->ci, o->p, o->own);
    } else {
      r = handle_of(v);
    }
    r.set_src(this);
    return r;
  }

  js::Value new_object_for(js::Value proto, ClassInfo* ci, void* p, Owned* own) {
    if (own) owned_ref(own);
    return S.host_object(&obj_class, new JsObj{ci, p, own}, proto);
  }

  // The value is not rooted. On failure a C++ exception.
  js::Value encode(const Var& v) {
    switch (v.kind()) {
      case Var::Nil: return js::Value::null();
      case Var::Bool: return js::Value::boolean(v.b());
      case Var::Int: {
        long long i = v.i();
        if (i >= -9007199254740991LL && i <= 9007199254740991LL) return js::Value::number(static_cast<double>(i));
        return help("big", {S.str(std::to_string(i))});
      }
      case Var::Float: return js::Value::number(v.d());
      case Var::Str:
        if (valid_utf8(v.s())) return S.str(v.s());
        return help("bytes", {S.array_buffer(v.s().data(), v.s().size())});  // not text: a Uint8Array of the bytes
      case Var::Arr: {
        js::Ref arr(S, S.array());
        std::uint32_t k = 0;
        for (const Var& e : v.a())
          if (!S.set_index(arr.get(), k++, encode(e))) throw_error(S.take_error());
        return arr.get();
      }
      case Var::Map: {
        js::Ref obj(S, S.object());
        for (std::size_t k = 0; k < v.a().size(); ++k)
          if (!S.define(obj.get(), v.keys()[k], encode(v.a()[k]))) throw_error(S.take_error());
        return obj.get();
      }
      case Var::Obj: {
        auto it = classes.find(v.ci());
        if (it == classes.end()) throw ConversionError("nfcpoly: class " + v.ci()->name + " is not defined in js");
        return new_object_for(it->second.proto.get(), v.ci(), v.ptr(), v.owned());
      }
      case Var::Script: {
        Handle* h = v.handle();
        if (!h->lang) throw ConversionError("nfcpoly: a script value whose interpreter is gone");
        if (h->lang == this) return static_cast<JHandle*>(h)->get();
        Var d = h->lang->to_var(v);  // from another language: by copy where it can be
        if (d.kind() == Var::Script)
          throw ConversionError(std::string("nfcpoly: a ") + h->lang->name() + " value cannot be passed to js");
        return encode(d);
      }
    }
    return js::Value::null();
  }

  // ---- errors ----
  // The host exception a HostError object carries, if exc is one (null otherwise).
  std::exception_ptr host_of(js::Value exc) {
    js::Value f;
    if (!exc.is_object()) return std::exception_ptr();
    if (!S.get(helpers.get(), "hostOf", &f)) {
      drop_error();
      return std::exception_ptr();
    }
    js::Result r = S.call(f, js::Value(), {exc});
    if (!r.ok() || S.host_class(r.value) != &exc_class) return std::exception_ptr();
    return *static_cast<std::exception_ptr*>(S.host_data(r.value));
  }

  std::string string_prop(js::Value obj, const char* prop, bool* found) {
    js::Value p;
    if (!S.get(obj, prop, &p)) {
      drop_error();
      p = js::Value();
    }
    *found = p.is_string();
    return S.str_utf8(p);
  }

  // The error of a call becomes the host's exception: the original C++ exception when the script carried one out unrescued,
  // else ScriptError (SyntaxError when the source did not parse). Never returns.
  [[noreturn]] void throw_error(const js::Result& e) {
    js::Ref exc(S, e.value);
    if (std::exception_ptr ep = host_of(exc.get())) std::rethrow_exception(ep);
    std::string cls = "Error", msg;
    std::vector<std::string> bt;
    if (exc.get().is_object()) {
      // An Error, or any object that looks like one: its name (an object without one is a plain "Error").
      bool found = false;
      std::string name = string_prop(exc.get(), "name", &found);
      if (found && !name.empty()) cls = name;
      if (!S.plain_object(exc.get()) && (!found || name == "Error")) {  // a subclass of Error that keeps the name: the constructor says more
        js::Value ctor;
        if (!S.get(exc.get(), "constructor", &ctor)) {
          drop_error();
        } else if (ctor.is_object()) {
          std::string cn = string_prop(ctor, "name", &found);
          if (found && !cn.empty()) cls = cn;
        }
      }
      msg = string_prop(exc.get(), "message", &found);
      if (!found) msg = to_text(exc.get());
      std::size_t pos = 0;
      while (pos < e.stack.size()) {
        std::size_t end = e.stack.find('\n', pos);
        if (end == std::string::npos) end = e.stack.size();
        std::string line = e.stack.substr(pos, end - pos);
        std::size_t b = line.find_first_not_of(" \t");
        if (b != std::string::npos) bt.push_back(line.substr(b));
        pos = end + 1;
      }
    } else {
      msg = to_text(exc.get());  // a thrown string, number, null ...
    }
    if (!e.parse_error) last_exc.set(exc.get());  // so that a trampoline can raise this very value again
    raise_script_error(this, cls, msg, std::move(bt), e.parse_error);
  }

  std::string to_text(js::Value v) {  // String(v), or a placeholder when that throws (a hostile toString)
    js::Value s = help("text", {v});
    return s.is_string() ? S.str_utf8(s) : "[uncaught value]";
  }

  // Runs the jobs that promises queued (microtasks), as an engine does when its stack empties. A job that throws is an
  // error of the host call that ran it (the first one, once every job has run).
  void run_jobs() {
    S.run_jobs();
    if (std::exception_ptr first = std::move(job_failure)) {
      job_failure = nullptr;
      std::rethrow_exception(first);
    }
  }

  Var finish(const js::Result& r) {  // the value of an outermost call, once its jobs have run
    if (!r.ok()) throw_error(r);
    js::Ref v(S, r.value);
    if (depth == 1) run_jobs();
    return decode(v.get());
  }

  // ---- Lang ----
  Var eval(std::string_view code) override {
    Entry entry(this);
    return finish(S.exec(code, "snippet"));
  }

  Var to_var(const Var& v) override { return deep_var(v, 0); }

  Var deep_var(const Var& v, int depth_) {
    if (v.kind() != Var::Script || v.handle()->lang != this) return v;
    js::Value jv = static_cast<JHandle*>(v.handle())->get();  // rooted by V
    js::Value e;
    if (S.plain_object(jv)) {
      if (depth_ > 100) throw ConversionError("nfcpoly: map nested too deeply (or cyclic)");
      std::vector<std::string> keys = S.keys(jv);
      std::vector<Var> vals;
      for (const std::string& k : keys) {
        if (!S.get(jv, k, &e)) throw_error(S.take_error());
        vals.push_back(deep_var(decode(e), depth_ + 1));
      }
      Var r = Var::map(std::move(keys), std::move(vals));
      r.set_src(this);
      return r;
    }
    if (S.kind(jv) != js::Kind::Array) return v;
    if (depth_ > 100) throw ConversionError("nfcpoly: array nested too deeply (or cyclic)");
    std::size_t n = S.length(jv);
    if (n > (1 << 24)) throw ConversionError("nfcpoly: array too long to convert");
    std::vector<Var> out;
    out.reserve(n);
    for (std::size_t k = 0; k < n; ++k) {
      if (!S.get_index(jv, static_cast<std::uint32_t>(k), &e)) throw_error(S.take_error());
      out.push_back(deep_var(decode(e), depth_ + 1));
    }
    Var r = Var::array(std::move(out));
    r.set_src(this);
    return r;
  }

  Var call(const Var& target, const std::string& method, const std::vector<Var>& args) override {
    Entry entry(this);
    js::Ref self(S, encode(target)), fn = self;
    if (!method.empty()) {  // without one the value itself is the function
      js::Value f;
      if (!S.get(self.get(), method, &f)) throw_error(S.take_error());
      fn.set(f);
    }
    std::vector<js::Ref> held;
    held.reserve(args.size());
    for (const Var& a : args) held.emplace_back(S, encode(a));
    std::vector<js::Value> av;
    for (const js::Ref& r : held) av.push_back(r.get());
    return finish(S.call(fn.get(), method.empty() ? js::Value() : self.get(), av));
  }

  std::string inspect(const Var& v) override {
    js::Ref o(S, encode(v));
    if (v.kind() != Var::Obj && o.get().t != js::T_BIGINT) {
      js::Value s = help("json", {o.get()});  // quoted strings, [..] and {..}
      if (s.is_string()) return S.str_utf8(s);
    }
    std::string t = to_text(o.get());
    if (t == "[uncaught value]") return type_name(v);
    return t;
  }

  std::string type_name(const Var& v) override {
    js::Ref o(S, encode(v));
    switch (o.get().t) {
      case js::T_NULL: return "null";
      case js::T_BOOL: return "boolean";
      case js::T_NUM: return "number";
      case js::T_BIGINT: return "bigint";
      case js::T_STR: return "string";
      case js::T_SYM: return "symbol";
      case js::T_OBJ: break;
      default: return "undefined";
    }
    js::Value ctor;
    if (!S.get(o.get(), "constructor", &ctor)) {
      drop_error();
    } else if (ctor.is_object()) {
      bool found = false;
      std::string n = string_prop(ctor, "name", &found);
      if (found && !n.empty()) return n;
    }
    return "Object";
  }

  // The JavaScript value of a Script value of this language; false for any other Var.
  bool own(const Var& v, js::Value& out) {
    if (v.kind() != Var::Script || v.handle()->lang != this) return false;
    out = static_cast<JHandle*>(v.handle())->get();
    return true;
  }
  bool is_array(const Var& v) override {
    js::Value x;
    return own(v, x) && S.kind(x) == js::Kind::Array;
  }
  bool is_map(const Var& v) override {
    js::Value x;
    return own(v, x) && S.plain_object(x);
  }
  bool bytes(const Var& v, std::string& out) override {  // a Uint8Array
    js::Value x;
    if (!own(v, x) || !x.is_object() || !S.truthy(help("isBytes", {x}))) return false;
    std::size_t n = 0;
    const std::uint8_t* p = S.buffer_bytes(x, &n);
    out.assign(reinterpret_cast<const char*>(p), p ? n : 0);
    return true;
  }

  // ---- declarations ----
  Bound* new_bound(Callable* c, ClassInfo* ci = nullptr, const std::string& name = std::string()) {
    bounds.push_back(std::unique_ptr<Bound>(new Bound{this, c, ci, name}));
    return bounds.back().get();
  }
  void define(js::Value obj, const std::string& name, js::Value v, bool enumerable) {
    if (!S.define(obj, name, v, enumerable)) throw_error(S.take_error());
  }
  // SET null: writing is an error that names WHAT.
  void accessor(js::Value obj, const std::string& name, Callable* get, Callable* set, const std::string& what, bool enumerable) {
    js::Value getter = S.native(name, fn_tramp, new_bound(get), 0);
    js::Value setter = set ? S.native(name, fn_tramp, new_bound(set), 1)
                           : S.native(name, readonly_tramp, new_bound(nullptr, nullptr, what), 1);
    help("accessor", {obj, S.str(name), getter, setter, js::Value::boolean(enumerable)});
  }

  void define_fn(const std::string& name, Callable* c) override {
    define(S.global(), name, S.native(name, fn_tramp, new_bound(c), c->arity()), true);
  }
  void define_value(const std::string& name, const Var& v) override { define(S.global(), name, encode(v), true); }
  void define_variable(const std::string& name, Callable* get, Callable* set) override {
    accessor(S.global(), name, get, set, "variable " + name, true);
  }
  void class_define(ClassInfo* ci) override {
    JsClass jc{js::Ref(S, S.native(ci->name, ctor_tramp, new_bound(nullptr, ci), 0)), js::Ref(S, S.object())};
    help("cls", {jc.ctor.get(), jc.proto.get()});
    define(jc.proto.get(), "toString", S.native("toString", tostring_tramp, new_bound(nullptr, ci), 0), false);
    define(S.global(), ci->name, jc.ctor.get(), false);
    classes[ci] = jc;
  }
  void class_method(ClassInfo* ci, const std::string& name, Callable* c) override {
    define(classes.at(ci).proto.get(), name, S.native(name, fn_tramp, new_bound(c), c->min_arity()), false);
  }
  void class_prop(ClassInfo* ci, const std::string& name, Callable* get, Callable* set) override {
    accessor(classes.at(ci).proto.get(), name, get, set, "field " + name + " of " + ci->name, false);
  }
  void class_ctor(ClassInfo*, Callable*) override {}  // the constructor function reads ClassInfo::ctor when it is called

  // ---- what the trampolines use ----
  js::NRes raise_pending(const Pending& p) {
    switch (p.kind) {
      case Pending::Existing: return S.raise(last_exc.get());
      case Pending::TypeErr: return S.error("TypeError", sanitized(p.msg));
      case Pending::Host: {
        js::Value ctor;
        if (!S.get(helpers.get(), "HostError", &ctor)) return js::NRes::err();
        js::Value holder = S.host_object(&exc_class, new std::exception_ptr(p.host));
        js::Result e = S.construct(ctor, {S.str(sanitized(p.msg)), holder});
        return S.raise(e.value);  // the HostError, or what kept it from being made
      }
      case Pending::Plain:
      case Pending::None: break;
    }
    return S.error("Error", sanitized(p.msg));
  }
};

// Runs BODY, the part of a trampoline that may throw C++ exceptions; every one becomes a JavaScript exception.
template <class F>
js::NRes guarded(JsLang* lang, F body) {
  Pending pend;
  try {
    return js::NRes::ret(body());
  } catch (const ScriptError& e) {
    if (e.owner() == lang && e.serial() == lang->exc_serial) {
      pend.kind = Pending::Existing;  // the script error this came from: raise that very value again
    } else {
      pend.kind = Pending::Plain;
      pend.msg = e.what();
    }
  } catch (const ConversionError& e) {
    pend.kind = Pending::TypeErr;
    pend.msg = e.what();
  } catch (const std::exception& e) {
    pend.kind = Pending::Host;
    pend.host = std::current_exception();
    pend.msg = e.what();
  } catch (...) {
    pend.kind = Pending::Host;
    pend.host = std::current_exception();
    pend.msg = "unknown C++ exception";
  }
  return lang->raise_pending(pend);
}

// A bound function, method, getter or setter.
js::NRes fn_tramp(js::State&, const js::CallArgs& a, void* data) {
  Bound* b = static_cast<Bound*>(data);
  JsLang* lang = b->lang;
  return guarded(lang, [&]() {
    if (!arity_fits(b->c, a.argc)) throw ConversionError(arity_message(b->c, a.argc));
    std::vector<Var> args;
    args.reserve(static_cast<std::size_t>(a.argc));
    for (int k = 0; k < a.argc; ++k) args.push_back(lang->decode(a[k]));
    arity_pad(b->c, args);
    Var selfv;
    const Var* sp = nullptr;
    if (b->c->wants_self()) {
      selfv = lang->decode(a.this_val);
      sp = &selfv;
    }
    Var r = b->c->invoke(sp, args.data());
    return lang->encode(r);
  });
}

js::NRes readonly_tramp(js::State& S, const js::CallArgs&, void* data) {
  return S.error("TypeError", static_cast<Bound*>(data)->name + " is read-only");
}

js::NRes tostring_tramp(js::State& S, const js::CallArgs&, void* data) {
  return js::NRes::ret(S.str("<" + static_cast<Bound*>(data)->ci->name + " object>"));
}

js::NRes ctor_tramp(js::State& S, const js::CallArgs& a, void* data) {
  Bound* b = static_cast<Bound*>(data);
  JsLang* lang = b->lang;
  ClassInfo* ci = b->ci;
  return guarded(lang, [&]() {
    if (!a.is_construct()) throw ConversionError("Class constructor " + ci->name + " cannot be invoked without 'new'");
    if (!ci->ctor) throw ConversionError(ci->name + " has no constructor (ClassBuilder::ctor)");
    if (a.argc != ci->ctor->arity())
      throw ConversionError("wrong number of arguments (given " + std::to_string(a.argc) + ", expected " +
                            std::to_string(ci->ctor->arity()) + ")");
    std::vector<Var> args;
    args.reserve(static_cast<std::size_t>(a.argc));
    for (int k = 0; k < a.argc; ++k) args.push_back(lang->decode(a[k]));
    Var r = ci->ctor->invoke(nullptr, args.data());  // a new object the script owns
    if (r.kind() != Var::Obj) throw ConversionError("nfcpoly: the constructor of " + ci->name + " did not make an object");
    js::Value proto;
    if (!S.get(a.new_target, "prototype", &proto)) lang->throw_error(S.take_error());  // a subclass in JavaScript keeps its own
    if (!proto.is_object()) proto = lang->classes.at(ci).proto.get();
    return lang->new_object_for(proto, r.ci(), r.ptr(), r.owned());
  });
}

std::unique_ptr<Lang> make_js(Impl* impl) { return std::unique_ptr<Lang>(new JsLang(impl)); }
// "quickjs" named this language when QuickJS ran it: programs that ask for it keep working.
LangRegistrar registrar("js", "javascript", "quickjs", &make_js);

// The JsLang the Value belongs to (it must be alive).
JsLang* lang_of_value(const Value& v) {
  const Var& var = v.var();
  Impl* impl = impl_for(var);  // throws Error when the Value is empty or its context is gone
  Lang* l = get_lang(impl, "js");
  const Lang* src = var.kind() == Var::Script ? var.handle()->lang : var.src();
  if (src != l) throw Error("nfcpoly: the Value does not come from the js language");
  return static_cast<JsLang*>(l);
}

}  // namespace
}  // namespace detail

nfcast::js::State& js_state(Context& ctx) { return *static_cast<detail::JsLang*>(detail::get_lang(ctx.impl(), "js"))->state; }

nfcast::js::Value js_value(const Value& v) { return detail::lang_of_value(v)->encode(v.var()); }

Value js_wrap(Context& ctx, nfcast::js::Value v) {
  return Value(static_cast<detail::JsLang*>(detail::get_lang(ctx.impl(), "js"))->decode(v));
}

}  // namespace nfcpoly
