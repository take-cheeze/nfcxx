// nfcpoly's C API (nfcpoly.h) over the C++ API (nfcpoly.hpp). See docs/notes/poly.md, "The C API".
//
// Every entry point catches what the C++ API throws and turns it into a status and the thread's last error; no exception
// leaves. A bound C function is a Callable whose invoke calls it and turns a failed status back into an exception for
// the backend's trampoline: the exception the API call that failed inside the callback caught (so a script error from a
// nested call is that very script error again, poly.md "Exceptions"), or a CHostError for nfcpoly_raise.
#include "nfcpoly.h"

#include <cstring>
#include <new>

#include "nfcpoly_lang.hpp"

struct nfcpoly_value {
  nfcpoly::Value v;
  std::string text;        // the bytes nfcpoly_value_as_string returns for a script string
  std::string inspected;   // nfcpoly_value_inspect, nfcpoly_value_class_name
  nfcpoly::detail::Var arr;  // a script array copied out once (Arr), for nfcpoly_value_array_*
  bool have_arr = false;
  explicit nfcpoly_value(nfcpoly::detail::Var var) : v(std::move(var)) {}
};

struct nfcpoly_class {
  nfcpoly::detail::Impl* impl;
  nfcpoly::detail::ClassInfo* ci;
  void (*destroy)(void*);
};

struct nfcpoly_context {
  nfcpoly::Context ctx;
  std::vector<std::unique_ptr<nfcpoly_class>> classes;
  std::vector<std::pair<void (*)(void*), void*>> userdata;  // freed after the interpreters are closed
  ~nfcpoly_context() {}
};

namespace {

using nfcpoly::detail::Callable;
using nfcpoly::detail::ClassInfo;
using nfcpoly::detail::Impl;
using nfcpoly::detail::Var;

// The error nfcpoly_raise records, as an exception: a bound function's error the script sees as a host error, and that
// comes back as this very exception (and so as its class and message) when nothing rescues it.
struct CHostError : std::runtime_error {
  std::string cls;
  CHostError(std::string c, const std::string& msg) : std::runtime_error(msg), cls(std::move(c)) {}
};

struct LastError {
  nfcpoly_status status = NFCPOLY_OK;
  std::string cls, msg;
  std::vector<std::string> backtrace;
  std::exception_ptr exc;  // what the failed call caught: rethrown when a callback returns the failure
  bool raised = false;     // nfcpoly_raise was called since the callback started
  std::string raise_cls, raise_msg;
};
LastError& last() {
  static thread_local LastError e;
  return e;
}

nfcpoly_status set_error(nfcpoly_status st, std::string cls, std::string msg, std::exception_ptr exc) {
  LastError& e = last();
  e.status = st;
  e.cls = std::move(cls);
  e.msg = std::move(msg);
  e.backtrace.clear();
  e.exc = std::move(exc);
  return st;
}

nfcpoly_status argument_error(const char* msg) {
  return set_error(NFCPOLY_ERR_ARGUMENT, "ArgumentError", msg, std::make_exception_ptr(nfcpoly::Error(msg)));
}

// "Class: message" (what() of SyntaxError) split at the first ": ".
void split_what(const std::string& what, std::string& cls, std::string& msg) {
  std::size_t at = what.find(": ");
  if (at == std::string::npos) {
    cls = "SyntaxError";
    msg = what;
  } else {
    cls = what.substr(0, at);
    msg = what.substr(at + 2);
  }
}

// The status for the exception being handled (called inside a catch).
nfcpoly_status translate() {
  std::exception_ptr exc = std::current_exception();
  try {
    throw;
  } catch (const CHostError& e) {
    return set_error(NFCPOLY_ERR_HOST, e.cls, e.what(), exc);
  } catch (const nfcpoly::ScriptError& e) {
    set_error(NFCPOLY_ERR_SCRIPT, e.class_name(), e.message(), exc);
    last().backtrace = e.backtrace();
    return NFCPOLY_ERR_SCRIPT;
  } catch (const nfcpoly::SyntaxError& e) {
    std::string cls, msg;
    split_what(e.what(), cls, msg);
    return set_error(NFCPOLY_ERR_SYNTAX, cls, msg, exc);
  } catch (const nfcpoly::ConversionError& e) {
    return set_error(NFCPOLY_ERR_CONVERSION, "ConversionError", e.what(), exc);
  } catch (const nfcpoly::UnsupportedLanguage& e) {
    return set_error(NFCPOLY_ERR_UNSUPPORTED, "UnsupportedLanguage", e.what(), exc);
  } catch (const nfcpoly::Error& e) {
    return set_error(NFCPOLY_ERR_OTHER, "Error", e.what(), exc);
  } catch (const std::bad_alloc&) {
    return set_error(NFCPOLY_ERR_OTHER, "NoMemoryError", "out of memory", exc);
  } catch (const std::exception& e) {
    return set_error(NFCPOLY_ERR_HOST, "HostError", e.what(), exc);
  } catch (...) {
    return set_error(NFCPOLY_ERR_HOST, "HostError", "a C++ exception that is not a std::exception", exc);
  }
}

#define NFCPOLY_GUARD(body)  \
  try {                      \
    body                     \
  } catch (...) {            \
    return translate();      \
  }

std::size_t length_of(const char* s, ptrdiff_t len) { return len < 0 ? std::strlen(s) : static_cast<std::size_t>(len); }

nfcpoly_value* make(Var v) { return new (std::nothrow) nfcpoly_value(std::move(v)); }

// After a callback returned STATUS: throw what the script should see.
[[noreturn]] void rethrow_failure(nfcpoly_status status) {
  LastError& e = last();
  if (e.raised) {
    e.raised = false;
    throw CHostError(e.raise_cls, e.raise_msg);
  }
  if (e.status == status && e.exc) std::rethrow_exception(e.exc);
  throw CHostError("HostError", "a bound function failed (status " + std::to_string(static_cast<int>(status)) + ")");
}

// Runs a callback with the arguments as borrowed nfcpoly_value pointers, and returns its result as a Var.
template <class F>
Var run_callback(const Var* args, int n, F&& fn) {
  std::vector<nfcpoly_value> vals;
  vals.reserve(static_cast<std::size_t>(n));
  for (int k = 0; k < n; ++k) vals.emplace_back(args[k]);
  std::vector<const nfcpoly_value*> ptrs;
  for (auto& v : vals) ptrs.push_back(&v);
  last().raised = false;
  nfcpoly_value* result = nullptr;
  nfcpoly_status st = fn(ptrs.empty() ? nullptr : ptrs.data(), ptrs.size(), &result);
  if (st != NFCPOLY_OK) {
    nfcpoly_value_free(result);
    rethrow_failure(st);
  }
  if (!result) return Var();
  Var out = result->v.var();
  nfcpoly_value_free(result);
  return out;
}

nfcpoly::detail::TypeDesc any_type() {
  nfcpoly::detail::TypeDesc d;
  d.kind = nfcpoly::detail::TypeDesc::Any;
  return d;
}
nfcpoly::detail::TypeDesc class_type(const void* key) {
  nfcpoly::detail::TypeDesc d;
  d.kind = nfcpoly::detail::TypeDesc::Class;
  d.key = key;
  return d;
}

void* self_object(const Var* self, ClassInfo* ci) {
  if (!self || self->kind() != Var::Obj || self->ci() != ci) nfcpoly::detail::conversion_error(self ? *self : Var(), ci->name.c_str());
  return self->ptr();
}

struct FnCallable : Callable {
  nfcpoly_fn fn;
  void* ud;
  int min, max;
  int arity() const override { return max; }
  int min_arity() const override { return min; }
  Var invoke(const Var*, const Var* args) override {
    return run_callback(args, max, [&](const nfcpoly_value* const* a, std::size_t n, nfcpoly_value** r) {
      return fn(ud, a, n, r);
    });
  }
  bool signature(nfcpoly::detail::Sig& s) const override {
    for (int k = 0; k < max; ++k) s.params.push_back(any_type());
    s.result = any_type();
    return true;
  }
};

struct MethodCallable : Callable {
  nfcpoly_method fn;
  void* ud;
  ClassInfo* ci;
  int min, max;
  bool setter = false;  // a property's setter: returns nil
  int arity() const override { return max; }
  int min_arity() const override { return min; }
  bool wants_self() const override { return true; }
  Var invoke(const Var* self, const Var* args) override {
    void* obj = self_object(self, ci);
    Var r = run_callback(args, max, [&](const nfcpoly_value* const* a, std::size_t n, nfcpoly_value** out) {
      return fn(ud, obj, a, n, out);
    });
    return setter ? Var() : r;
  }
  bool signature(nfcpoly::detail::Sig& s) const override {
    s.params.push_back(class_type(ci->key));
    for (int k = 0; k < max; ++k) s.params.push_back(any_type());
    if (setter) s.result.kind = nfcpoly::detail::TypeDesc::Void;
    else s.result = any_type();
    return true;
  }
};

void no_destroy(void*) {}

struct CtorCallable : Callable {
  nfcpoly_ctor fn;
  void* ud;
  nfcpoly_class* cls;
  int min, max;
  int arity() const override { return max; }
  int min_arity() const override { return min; }
  Var invoke(const Var*, const Var* args) override {
    void* obj = nullptr;
    // the object comes back through the result slot's pointer: the callback sets *obj
    std::vector<nfcpoly_value> vals;
    vals.reserve(static_cast<std::size_t>(max));
    for (int k = 0; k < max; ++k) vals.emplace_back(args[k]);
    std::vector<const nfcpoly_value*> ptrs;
    for (auto& v : vals) ptrs.push_back(&v);
    last().raised = false;
    nfcpoly_status st = fn(ud, ptrs.empty() ? nullptr : ptrs.data(), ptrs.size(), &obj);
    if (st != NFCPOLY_OK) rethrow_failure(st);
    if (!obj) throw CHostError("HostError", cls->ci->name + ": the constructor made no object");
    nfcpoly::detail::Owned* o = new nfcpoly::detail::Owned{obj, cls->destroy ? cls->destroy : &no_destroy, 1};
    Var v = Var::object(cls->ci, obj, o);
    nfcpoly::detail::owned_unref(o);
    return v;
  }
  bool signature(nfcpoly::detail::Sig& s) const override {
    for (int k = 0; k < max; ++k) s.params.push_back(any_type());
    s.result = class_type(cls->ci->key);
    return true;
  }
};

struct GetCallable : Callable {
  nfcpoly_getter get;
  void* ud;
  int arity() const override { return 0; }
  Var invoke(const Var*, const Var*) override {
    return run_callback(nullptr, 0, [&](const nfcpoly_value* const*, std::size_t, nfcpoly_value** r) { return get(ud, r); });
  }
  bool signature(nfcpoly::detail::Sig& s) const override {
    s.result = any_type();
    return true;
  }
};

struct SetCallable : Callable {
  nfcpoly_setter set;
  void* ud;
  int arity() const override { return 1; }
  Var invoke(const Var*, const Var* args) override {
    run_callback(args, 1, [&](const nfcpoly_value* const* a, std::size_t, nfcpoly_value**) { return set(ud, a[0]); });
    return Var();
  }
  bool signature(nfcpoly::detail::Sig& s) const override {
    s.params.push_back(any_type());
    s.result.kind = nfcpoly::detail::TypeDesc::Void;
    return true;
  }
};

bool bad_arity(int min_args, int max_args) { return min_args < 0 || max_args < min_args || max_args > 64; }

std::vector<Var> arg_vars(const nfcpoly_value* const* args, size_t nargs) {
  std::vector<Var> out;
  out.reserve(nargs);
  for (size_t k = 0; k < nargs; ++k) out.push_back(args[k] ? args[k]->v.var() : Var());
  return out;
}

// The plain array behind V (a C array, or a script array copied out of its interpreter once); null if V is not one.
const Var* array_of(nfcpoly_value* v) {
  const Var& var = v->v.var();
  if (var.kind() == Var::Arr) return &var;
  if (v->have_arr) return &v->arr;
  if (var.kind() != Var::Script || !nfcpoly::detail::is_array_value(var)) return nullptr;
  Var d = nfcpoly::detail::deep(var);
  if (d.kind() != Var::Arr) return nullptr;
  v->arr = std::move(d);
  v->have_arr = true;
  return &v->arr;
}

}  // namespace

extern "C" {

// ---- errors ----------------------------------------------------------------------------------------------------------
nfcpoly_status nfcpoly_error_status(void) { return last().status; }
const char* nfcpoly_error_class(void) { return last().cls.c_str(); }
const char* nfcpoly_error_message(void) { return last().msg.c_str(); }
size_t nfcpoly_error_backtrace_len(void) { return last().backtrace.size(); }
const char* nfcpoly_error_backtrace_at(size_t i) {
  return i < last().backtrace.size() ? last().backtrace[i].c_str() : nullptr;
}
void nfcpoly_error_clear(void) {
  LastError& e = last();
  e.status = NFCPOLY_OK;
  e.cls.clear();
  e.msg.clear();
  e.backtrace.clear();
  e.exc = nullptr;
}

nfcpoly_status nfcpoly_raise(const char* cls, const char* message) {
  LastError& e = last();
  e.raised = true;
  e.raise_cls = cls && *cls ? cls : "HostError";
  e.raise_msg = message ? message : "";
  set_error(NFCPOLY_ERR_HOST, e.raise_cls, e.raise_msg, nullptr);
  return NFCPOLY_ERR_HOST;
}

// ---- languages and contexts --------------------------------------------------------------------------------------
const char* nfcpoly_language(size_t i) {
  static std::vector<std::string>* names = nullptr;
  try {
    if (!names) names = new std::vector<std::string>(nfcpoly::Context::languages());
  } catch (...) {
    return nullptr;
  }
  return i < names->size() ? (*names)[i].c_str() : nullptr;
}

nfcpoly_context* nfcpoly_context_new(void) {
  try {
    return new nfcpoly_context;
  } catch (...) {
    translate();
    return nullptr;
  }
}

void nfcpoly_context_free(nfcpoly_context* ctx) {
  if (!ctx) return;
  std::vector<std::pair<void (*)(void*), void*>> ud = std::move(ctx->userdata);
  try {
    delete ctx;
  } catch (...) {
    translate();
  }
  for (auto& p : ud)
    if (p.first) p.first(p.second);
}

nfcpoly_status nfcpoly_eval(nfcpoly_context* ctx, const char* language, const char* code, ptrdiff_t len,
                            nfcpoly_value** out) {
  if (!ctx || !language || !code) return argument_error("nfcpoly_eval: null argument");
  NFCPOLY_GUARD({
    nfcpoly::Value v = ctx->ctx.eval_value(language, std::string_view(code, length_of(code, len)));
    if (out) *out = new nfcpoly_value(v.var());
    return NFCPOLY_OK;
  })
}

// ---- values -------------------------------------------------------------------------------------------------------
nfcpoly_value* nfcpoly_value_nil(void) { return make(Var()); }
nfcpoly_value* nfcpoly_value_bool(int b) { return make(Var::boolean(b != 0)); }
nfcpoly_value* nfcpoly_value_int(int64_t i) { return make(Var::integer(static_cast<long long>(i))); }
nfcpoly_value* nfcpoly_value_float(double d) { return make(Var::real(d)); }
nfcpoly_value* nfcpoly_value_string(const char* s, ptrdiff_t len) {
  if (!s) return make(Var());
  try {
    return make(Var::string(std::string(s, length_of(s, len))));
  } catch (...) {
    translate();
    return nullptr;
  }
}
nfcpoly_value* nfcpoly_value_array(const nfcpoly_value* const* items, size_t n) {
  try {
    return make(Var::array(arg_vars(items, items ? n : 0)));
  } catch (...) {
    translate();
    return nullptr;
  }
}
nfcpoly_value* nfcpoly_value_copy(const nfcpoly_value* v) { return v ? make(v->v.var()) : nullptr; }
void nfcpoly_value_free(nfcpoly_value* v) {
  try {
    delete v;
  } catch (...) {
    translate();
  }
}

nfcpoly_kind nfcpoly_value_kind(const nfcpoly_value* v) {
  if (!v) return NFCPOLY_NIL;
  const Var& var = v->v.var();
  switch (var.kind()) {
    case Var::Nil: return NFCPOLY_NIL;
    case Var::Bool: return NFCPOLY_BOOL;
    case Var::Int: return NFCPOLY_INT;
    case Var::Float: return NFCPOLY_FLOAT;
    case Var::Str: return NFCPOLY_STRING;
    case Var::Arr: return NFCPOLY_ARRAY;
    case Var::Obj: return NFCPOLY_OBJECT;
    case Var::Script: break;
  }
  try {
    if (nfcpoly::detail::is_array_value(var)) return NFCPOLY_ARRAY;
  } catch (...) {
  }
  return NFCPOLY_SCRIPT;
}

nfcpoly_status nfcpoly_value_as_bool(const nfcpoly_value* v, int* out) {
  if (!v || !out) return argument_error("nfcpoly_value_as_bool: null argument");
  NFCPOLY_GUARD({
    *out = v->v.as<bool>() ? 1 : 0;
    return NFCPOLY_OK;
  })
}
nfcpoly_status nfcpoly_value_as_int(const nfcpoly_value* v, int64_t* out) {
  if (!v || !out) return argument_error("nfcpoly_value_as_int: null argument");
  NFCPOLY_GUARD({
    *out = static_cast<int64_t>(v->v.as<long long>());
    return NFCPOLY_OK;
  })
}
nfcpoly_status nfcpoly_value_as_float(const nfcpoly_value* v, double* out) {
  if (!v || !out) return argument_error("nfcpoly_value_as_float: null argument");
  NFCPOLY_GUARD({
    *out = v->v.as<double>();
    return NFCPOLY_OK;
  })
}
nfcpoly_status nfcpoly_value_as_string(nfcpoly_value* v, const char** ptr, size_t* len) {
  if (!v || !ptr || !len) return argument_error("nfcpoly_value_as_string: null argument");
  NFCPOLY_GUARD({
    const Var& var = v->v.var();
    if (var.kind() == Var::Str) {
      *ptr = var.s().c_str();
      *len = var.s().size();
    } else {
      v->text = v->v.as<std::string>();
      *ptr = v->text.c_str();
      *len = v->text.size();
    }
    return NFCPOLY_OK;
  })
}
nfcpoly_status nfcpoly_value_array_len(nfcpoly_value* v, size_t* out) {
  if (!v || !out) return argument_error("nfcpoly_value_array_len: null argument");
  NFCPOLY_GUARD({
    const Var* a = array_of(v);
    if (!a) nfcpoly::detail::conversion_error(v->v.var(), "array");
    *out = a->a().size();
    return NFCPOLY_OK;
  })
}
nfcpoly_status nfcpoly_value_array_get(nfcpoly_value* v, size_t i, nfcpoly_value** out) {
  if (!v || !out) return argument_error("nfcpoly_value_array_get: null argument");
  NFCPOLY_GUARD({
    const Var* a = array_of(v);
    if (!a) nfcpoly::detail::conversion_error(v->v.var(), "array");
    if (i >= a->a().size()) return argument_error("nfcpoly_value_array_get: index out of range");
    *out = new nfcpoly_value(a->a()[i]);
    return NFCPOLY_OK;
  })
}
const char* nfcpoly_value_inspect(nfcpoly_value* v) {
  if (!v) return "nil";
  try {
    v->inspected = v->v.inspect();
  } catch (...) {
    translate();
    v->inspected = "?";
  }
  return v->inspected.c_str();
}
const char* nfcpoly_value_class_name(nfcpoly_value* v) {
  if (!v) return "nil";
  try {
    v->inspected = v->v.class_name();
  } catch (...) {
    translate();
    v->inspected = "?";
  }
  return v->inspected.c_str();
}

nfcpoly_status nfcpoly_value_call(const nfcpoly_value* v, const char* method, const nfcpoly_value* const* args,
                                  size_t nargs, nfcpoly_value** out) {
  if (!v || (nargs && !args)) return argument_error("nfcpoly_value_call: null argument");
  NFCPOLY_GUARD({
    Var r = nfcpoly::detail::call_in(v->v.var(), method ? method : "", arg_vars(args, nargs));
    if (out) *out = new nfcpoly_value(std::move(r));
    return NFCPOLY_OK;
  })
}
nfcpoly_status nfcpoly_value_execute(const nfcpoly_value* v, const nfcpoly_value* const* args, size_t nargs,
                                     nfcpoly_value** out) {
  return nfcpoly_value_call(v, "", args, nargs, out);
}

// ---- sharing with scripts ------------------------------------------------------------------------------------------
nfcpoly_status nfcpoly_bind_fn(nfcpoly_context* ctx, const char* name, int min_args, int max_args, nfcpoly_fn fn,
                               void* userdata, void (*free_userdata)(void*)) {
  if (!ctx || !name || !fn) return argument_error("nfcpoly_bind_fn: null argument");
  if (bad_arity(min_args, max_args)) return argument_error("nfcpoly_bind_fn: need 0 <= min_args <= max_args <= 64");
  NFCPOLY_GUARD({
    std::unique_ptr<FnCallable> c(new FnCallable);
    c->impl = ctx->ctx.impl();
    c->fn = fn;
    c->ud = userdata;
    c->min = min_args;
    c->max = max_args;
    nfcpoly::detail::declare_fn(ctx->ctx.impl(), name, std::move(c));
    if (free_userdata) ctx->userdata.emplace_back(free_userdata, userdata);
    return NFCPOLY_OK;
  })
}

nfcpoly_status nfcpoly_set(nfcpoly_context* ctx, const char* name, const nfcpoly_value* value) {
  if (!ctx || !name) return argument_error("nfcpoly_set: null argument");
  NFCPOLY_GUARD({
    nfcpoly::detail::declare_value(ctx->ctx.impl(), name, value ? value->v.var() : Var());
    return NFCPOLY_OK;
  })
}

nfcpoly_status nfcpoly_bind_variable(nfcpoly_context* ctx, const char* name, nfcpoly_getter get, nfcpoly_setter set,
                                     void* userdata, void (*free_userdata)(void*)) {
  if (!ctx || !name || !get) return argument_error("nfcpoly_bind_variable: null argument");
  NFCPOLY_GUARD({
    std::unique_ptr<GetCallable> g(new GetCallable);
    g->impl = ctx->ctx.impl();
    g->get = get;
    g->ud = userdata;
    std::unique_ptr<SetCallable> s;
    if (set) {
      s.reset(new SetCallable);
      s->impl = ctx->ctx.impl();
      s->set = set;
      s->ud = userdata;
    }
    nfcpoly::detail::declare_variable(ctx->ctx.impl(), name, std::move(g), std::move(s));
    if (free_userdata) ctx->userdata.emplace_back(free_userdata, userdata);
    return NFCPOLY_OK;
  })
}

nfcpoly_status nfcpoly_def_class(nfcpoly_context* ctx, const char* name, void (*destroy)(void*), nfcpoly_class** out) {
  if (!ctx || !name || !out) return argument_error("nfcpoly_def_class: null argument");
  NFCPOLY_GUARD({
    // The class's identity is the address of a byte that is never freed: a ClassInfo (never freed either) keeps it as
    // its key, and a key must not be reused by another class while a value of this one may still be around.
    const char* key = new char(0);
    std::unique_ptr<nfcpoly_class> cls(new nfcpoly_class);
    cls->impl = ctx->ctx.impl();
    cls->destroy = destroy;
    cls->ci = nfcpoly::detail::declare_class(ctx->ctx.impl(), key, name);
    *out = cls.get();
    ctx->classes.push_back(std::move(cls));
    return NFCPOLY_OK;
  })
}

nfcpoly_status nfcpoly_class_ctor(nfcpoly_class* cls, int min_args, int max_args, nfcpoly_ctor fn, void* userdata) {
  if (!cls || !fn) return argument_error("nfcpoly_class_ctor: null argument");
  if (bad_arity(min_args, max_args)) return argument_error("nfcpoly_class_ctor: need 0 <= min_args <= max_args <= 64");
  NFCPOLY_GUARD({
    std::unique_ptr<CtorCallable> c(new CtorCallable);
    c->impl = cls->impl;
    c->fn = fn;
    c->ud = userdata;
    c->cls = cls;
    c->min = min_args;
    c->max = max_args;
    nfcpoly::detail::declare_ctor(cls->impl, cls->ci, std::move(c));
    return NFCPOLY_OK;
  })
}

nfcpoly_status nfcpoly_class_method(nfcpoly_class* cls, const char* name, int min_args, int max_args, nfcpoly_method fn,
                                    void* userdata) {
  if (!cls || !name || !fn) return argument_error("nfcpoly_class_method: null argument");
  if (bad_arity(min_args, max_args)) return argument_error("nfcpoly_class_method: need 0 <= min_args <= max_args <= 64");
  NFCPOLY_GUARD({
    std::unique_ptr<MethodCallable> c(new MethodCallable);
    c->impl = cls->impl;
    c->fn = fn;
    c->ud = userdata;
    c->ci = cls->ci;
    c->min = min_args;
    c->max = max_args;
    nfcpoly::detail::declare_method(cls->impl, cls->ci, name, std::move(c));
    return NFCPOLY_OK;
  })
}

nfcpoly_status nfcpoly_class_property(nfcpoly_class* cls, const char* name, nfcpoly_method get, nfcpoly_method set,
                                      void* userdata) {
  if (!cls || !name || !get) return argument_error("nfcpoly_class_property: null argument");
  NFCPOLY_GUARD({
    std::unique_ptr<MethodCallable> g(new MethodCallable);
    g->impl = cls->impl;
    g->fn = get;
    g->ud = userdata;
    g->ci = cls->ci;
    g->min = g->max = 0;
    std::unique_ptr<MethodCallable> s;
    if (set) {
      s.reset(new MethodCallable);
      s->impl = cls->impl;
      s->fn = set;
      s->ud = userdata;
      s->ci = cls->ci;
      s->min = s->max = 1;
      s->setter = true;
    }
    nfcpoly::detail::declare_prop(cls->impl, cls->ci, name, std::move(g), std::move(s));
    return NFCPOLY_OK;
  })
}

nfcpoly_value* nfcpoly_value_object(nfcpoly_class* cls, void* obj, int owned) {
  if (!cls) return nullptr;
  if (!obj) return make(Var());
  try {
    if (!owned) return make(Var::object(cls->ci, obj, nullptr));
    nfcpoly::detail::Owned* o = new nfcpoly::detail::Owned{obj, cls->destroy ? cls->destroy : &no_destroy, 1};
    Var v = Var::object(cls->ci, obj, o);
    nfcpoly::detail::owned_unref(o);
    return make(std::move(v));
  } catch (...) {
    translate();
    return nullptr;
  }
}

nfcpoly_status nfcpoly_value_as_object(const nfcpoly_value* v, nfcpoly_class* cls, int allow_nil, void** out) {
  if (!v || !cls || !out) return argument_error("nfcpoly_value_as_object: null argument");
  NFCPOLY_GUARD({
    const Var& var = v->v.var();
    if (allow_nil && var.kind() == Var::Nil) {
      *out = nullptr;
      return NFCPOLY_OK;
    }
    if (var.kind() != Var::Obj || var.ci() != cls->ci) nfcpoly::detail::conversion_error(var, cls->ci->name.c_str());
    *out = var.ptr();
    return NFCPOLY_OK;
  })
}

}  // extern "C"
