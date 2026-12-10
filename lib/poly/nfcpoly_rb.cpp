// nfcpoly Ruby backend: Ruby run by nfcast-rb's World over the mrbbc runtime (scripts/setup-poly-rb.sh builds the engine,
// build/poly-rb/libnfcrb.so). See docs/notes/poly.md, "Ruby".
//
// A snippet is compiled when it is evaluated (mrbc_rb to mruby bytecode, mrbbc_lower to IR: nfcast_rb::PipelineCompiler) and
// loaded as the World's next module, whose top level runs once; later snippets call, reopen and subclass what earlier ones
// defined. The host side is the mruby API of the mrbbc compatibility layer in its C++ exceptions mode (nfcpoly_rb.hpp).
//
// Exceptions. The runtime raises with longjmp. A longjmp must not cross a C++ frame with something to destroy, nor (on nfcxx,
// whose exceptions are EDG's) a frame with a live try block: the handlers' stack would point at dead frames. The layer's mode
// keeps C++ frames out of the runtime's raises: in C++ code a raise is a C++ throw (nfcx_cxx_raise), a call into Ruby runs
// under the runtime's protection and throws what was raised, and the method hook runs a C function inside a C++ try and
// raises what it threw only once its frames are gone. So the rules of nfcpoly_lang.hpp hold as with mruby built as C++: a
// script raise crossing a bound function's frame (mrb_funcall from C++) unwinds it and runs its destructors.
//
// One engine per process (the World is one per process): every Context's Ruby is the same runtime. What a Context binds is
// defined in that runtime; a method or a class bound by a Context that is gone raises NoMethodError (the trampolines check the
// Context's language), and when the last Ruby language of the process closes, the globals its scripts set are cleared and a
// collection runs, so the C++ objects that only those held are released.
#include "nfcpoly_rb.hpp"

#include <cctype>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <set>

#include "nfcast_rb_capi.h"
#include "nfcpoly_lang.hpp"

namespace nfcpoly {
namespace detail {

namespace {

struct RubyLang;

// ---- the process's engine ----

struct Engine {
  mrb_state* M = nullptr;
  mrb_ccontext* cxt = nullptr;
  RClass* host_error = nullptr;  // NfcPoly::HostError < RuntimeError: a C++ exception that entered a script
  MV host_error_class{};         // its class value
  std::string failure;           // why the engine did not start
};

// The load of the layer (mrb_load_nstring_cxt): the World's eval. It does not raise or throw.
bool load_hook(mrb_state* M, const char* src, size_t len, const char* filename, mrb_value* ret, mrb_value* exc) {
  NfcastRbError err;
  std::memset(&err, 0, sizeof err);
  if (nfcast_rb_eval(src, len, filename, ret, &err)) return true;
  if (mrbbc_tag(&err.exception) == MRBBC_OBJ) {
    *exc = err.exception;
    return false;
  }
  // a compile error (SyntaxError; ScriptError for a construct the compile refuses), or an error with no object
  MrbbcCallError e;
  std::memset(&e, 0, sizeof e);
  std::snprintf(e.kind, sizeof e.kind, "%s", err.kind);
  std::snprintf(e.message, sizeof e.message, "%s", err.message);
  e.exception = mrb_nil_value();
  mrbbc_rescue_class(exc, &e);
  if (mrbbc_tag(exc) != MRBBC_OBJ) {
    std::snprintf(e.kind, sizeof e.kind, "%s", "ScriptError");
    e.exception = mrb_nil_value();
    mrbbc_rescue_class(exc, &e);
  }
  (void)M;
  return false;
}

// The layer's call of a name neither a program nor the layer has: the World's send (inside the layer's protection).
bool funcall_hook(mrb_state*, mrb_value recv, const char* name, mrb_int argc, const mrb_value* argv, mrb_value blk,
                  mrb_value* out) {
  nfcast_rb_send(&recv, name, static_cast<long>(argc), argv, mrbbc_tag(&blk) == MRBBC_NIL ? nullptr : &blk, out);
  return true;
}

mrb_value gc_start(mrb_state*, mrb_value) {
  mrbbc_gc_collect();
  return mrb_nil_value();
}

Engine& engine() {
  static Engine e;
  static bool started = false;
  if (started) return e;
  started = true;
  char err[512] = "";
  if (!nfcast_rb_open(nullptr, nullptr, err, sizeof err)) {
    e.failure = err;
    return e;
  }
  nfcx_load_hook = load_hook;
  nfcx_funcall_hook = funcall_hook;
  e.M = mrb_open();
  e.cxt = mrb_ccontext_new(e.M);
  mrb_ccontext_filename(e.M, e.cxt, "snippet");
  RClass* mod = mrb_define_module(e.M, "NfcPoly");
  e.host_error = mrb_define_class_under(e.M, mod, "HostError", mrb_exc_get(e.M, "RuntimeError"));
  e.host_error_class = nfcx_class_value(e.host_error);
  mrbbc_gc_register(&e.host_error_class);
  // GC.start, which the runtime's GC module (a closed world's: GC.stat) does not have: a full collection
  MV gc_module;
  mrbbc_getconst(&gc_module, "GC");
  if (mrbbc_tag(&gc_module) == MRBBC_CLS) {
    mrb_define_class_method(e.M, nfcx_class_of_value(gc_module), "start", gc_start, MRB_ARGS_NONE());
  }
  return e;
}

// ---- the languages that are open ----

unsigned long g_serials = 0;
std::map<unsigned long, RubyLang*>& live() {
  static std::map<unsigned long, RubyLang*> m;
  return m;
}
RubyLang* lang_by_serial(unsigned long s) {
  auto it = live().find(s);
  return it == live().end() ? nullptr : it->second;
}

// What a script object of a bound class holds: the C++ object, and the shared ownership record when the scripts own it.
struct Wrapper {
  void* p;
  Owned* own;
};
void wrapper_free(mrb_state*, void* p) {
  Wrapper* w = static_cast<Wrapper*>(p);
  if (w->own) owned_unref(w->own);
  delete w;
}

// A bound class. Kept for the process (never freed): the runtime's objects of the class point at its type, and they may
// outlive the Context (until the collector frees them, which runs wrapper_free).
struct MClass {
  mrb_data_type type;  // first member: a data object's type pointer is also its MClass
  ClassInfo* ci = nullptr;
  unsigned long serial = 0;  // the language that bound it
  RClass* klass = nullptr;
  MV klass_value{};
};

struct MHandle : Handle {
  mrb_value v;
  bool held;
  MHandle(Lang* l, Impl* i, mrb_value val) : Handle(l, i), v(val), held(!mrb_immediate_p(val)) {
    if (held) mrbbc_gc_register(&v);
  }
  ~MHandle() override { release(); }
  void orphan() override { release(); }  // the runtime stays: only the value is let go
  void release() {
    if (held) mrbbc_gc_unregister(&v);
    held = false;
  }
};

// A C++ exception carried by a script exception object (the hidden instance variable kHostIvar), so that it can come back out
// unchanged.
struct HostExc {
  std::exception_ptr ep;
};
const char host_exc_domain = 0;
const char kHostIvar[] = "__nfcpoly_host";
void host_exc_release(void* p) { delete static_cast<HostExc*>(p); }

std::string str_of(mrb_value v) {
  const char* p = nullptr;
  long n = 0;
  if (mrbbc_tag(&v) != MRBBC_STR || !mrbbc_str_view(&v, &p, &n)) return std::string();
  return std::string(p, static_cast<std::size_t>(n));
}

// An exception object of class CLS (a class value) with the message MSG.
mrb_value new_exception(const MV& cls, const std::string& msg) {
  mrb_value exc, m = mrb_nil_value();
  mrbbc_alloc(&exc, &cls);
  mrbbc_setiv(&exc, "mesg", &m);
  mrbbc_str_new(&m, msg.data(), static_cast<long>(msg.size()));
  mrbbc_setiv(&exc, "mesg", &m);
  return exc;
}

[[noreturn]] void raise_class(const char* cls, const std::string& msg) { nfcx_raise_cxx(cls, msg.c_str()); }

// Values registered with the collector while they are held (the arguments of a call: a collection may run while the next
// one is made, and the conservative collector does not scan the heap).
struct Roots {
  std::vector<mrb_value> v;
  ~Roots() {
    for (std::size_t k = v.size(); k > 0; --k) mrbbc_gc_unregister(&v[k - 1]);
  }
  void add(mrb_value x) {
    v.push_back(x);
    mrbbc_gc_register(&x);
  }
};

mrb_value trampoline(mrb_state* mrb, mrb_value self);
mrb_value value_trampoline(mrb_state* mrb, mrb_value self);

struct RubyLang : Lang {
  Engine& E;
  mrb_state* mrb;
  unsigned long serial;
  mrb_value last_exc = mrb_nil_value();  // the last script exception handed out (registered)
  std::map<ClassInfo*, MClass*> classes;
  std::set<std::string> globals;  // the globals the scripts of this language set (cleared when it closes, see ~RubyLang)

  explicit RubyLang(Impl* i) : Lang(i), E(engine()), mrb(E.M), serial(++g_serials) {
    if (!mrb) throw Error("nfcpoly: the Ruby engine did not start: " + E.failure);
    live()[serial] = this;
  }
  ~RubyLang() override {
    set_last_exc(mrb_nil_value());
    live().erase(serial);
    for (const std::string& n : locals) {  // the hidden globals of the top-level locals
      mrb_value nil = mrb_nil_value();
      mrbbc_setglobal(local_global(n).c_str(), &nil);
    }
    // What its scripts left in globals goes, but for a global another open language's scripts set too (the globals are the
    // process's: one runtime); then the objects only those held are collected, which finalizes the host objects they own.
    for (const std::string& g : globals) {
      bool shared = false;
      for (const auto& [s, other] : live()) shared = shared || other->globals.count(g) != 0;
      if (shared) continue;
      mrb_value nil = mrb_nil_value();
      mrbbc_setglobal(g.c_str(), &nil);
    }
    nfcast_rb_collect();
  }
  const char* name() const override { return "ruby"; }

  void set_last_exc(mrb_value e) {
    if (!mrb_immediate_p(last_exc)) mrbbc_gc_unregister(&last_exc);
    last_exc = e;
    if (!mrb_immediate_p(last_exc)) mrbbc_gc_register(&last_exc);
  }

  // ---- values ----
  MClass* bound_class_of(mrb_value v) {
    if (mrbbc_tag(&v) != MRBBC_OBJ) return nullptr;
    const mrb_data_type* t = DATA_TYPE(v);
    if (!t || t->dfree != wrapper_free) return nullptr;
    return reinterpret_cast<MClass*>(const_cast<mrb_data_type*>(t));
  }

  Var decode(mrb_value v) {  // shallow
    Var r;
    long long i = 0;
    switch (mrbbc_tag(&v)) {
      case MRBBC_NIL: break;
      case MRBBC_TRUE: r = Var::boolean(true); break;
      case MRBBC_FALSE: r = Var::boolean(false); break;
      case MRBBC_INT: {
        int64_t x = 0;
        mrbbc_int_read(&v, &x);
        i = static_cast<long long>(x);
        r = Var::integer(i);
        break;
      }
      case MRBBC_FLT: {
        long long bits = mrbbc_flt_bits(&v);
        double d;
        std::memcpy(&d, &bits, sizeof d);
        r = Var::real(d);
        break;
      }
      case MRBBC_STR: r = Var::string(str_of(v)); break;
      default: {
        MClass* mc = bound_class_of(v);
        Wrapper* w = mc ? static_cast<Wrapper*>(DATA_PTR(v)) : nullptr;
        if (w && lang_by_serial(mc->serial) && mc->ci) {
          r = Var::object(mc->ci, w->p, w->own);
        } else {
          r = Var::script(new MHandle(this, impl, v));
        }
      }
    }
    r.set_src(this);
    return r;
  }

  mrb_value encode(const Var& v) {
    mrb_value out;
    switch (v.kind()) {
      case Var::Nil: return mrb_nil_value();
      case Var::Bool: return mrb_bool_value(v.b());
      case Var::Int: mrbbc_int_new(&out, v.i()); return out;
      case Var::Float: mrbbc_flt_box(&out, v.d()); return out;
      case Var::Str: mrbbc_str_new(&out, v.s().data(), static_cast<long>(v.s().size())); return out;
      case Var::Arr: {
        mrbbc_ary_new(&out, static_cast<long>(v.a().size()));
        for (const Var& e : v.a()) {
          mrb_value x = encode(e);
          mrbbc_ary_push(&out, &x);
        }
        return out;
      }
      case Var::Map: {  // a Hash with String keys
        mrbbc_hash_new(&out, static_cast<long>(v.a().size()));
        for (std::size_t k = 0; k < v.a().size(); ++k) {
          mrb_value key, val = encode(v.a()[k]);
          mrbbc_str_new(&key, v.keys()[k].data(), static_cast<long>(v.keys()[k].size()));
          mrbbc_hash_set(&out, &key, &val);
        }
        return out;
      }
      case Var::Obj: {
        auto it = classes.find(v.ci());
        if (it == classes.end()) throw ConversionError("nfcpoly: class " + v.ci()->name + " is not defined in ruby");
        mrbbc_alloc(&out, &it->second->klass_value);
        Wrapper* w = new Wrapper{v.ptr(), v.owned()};
        if (w->own) owned_ref(w->own);
        mrb_data_init(out, w, &it->second->type);
        return out;
      }
      case Var::Script: {
        Handle* h = v.handle();
        if (!h->lang) throw ConversionError("nfcpoly: a script value whose interpreter is gone");
        if (h->lang == this) return static_cast<MHandle*>(h)->v;
        if (std::strcmp(h->lang->name(), "ruby") == 0) return static_cast<MHandle*>(h)->v;  // another Context's: one runtime
        Var d = h->lang->to_var(v);  // from another language: by copy where it can be
        if (d.kind() == Var::Script)
          throw ConversionError(std::string("nfcpoly: a ") + h->lang->name() + " value cannot be passed to ruby");
        return encode(d);
      }
    }
    return mrb_nil_value();
  }

  // ---- Lang ----
  // Top-level locals persist between evals, as they do in mruby's loads with one compile context. A module's locals are its
  // own, so a snippet is wrapped: the locals of the earlier snippets are read from hidden globals first, and the locals it
  // assigns (and those) are written back at its end, in an ensure. The locals a snippet assigns are found in its text
  // (assigned_locals); one assigned only inside a method or a block is kept too, which is harmless.
  std::set<std::string> locals;
  std::string local_global(const std::string& n) const { return "$__nfcpoly" + std::to_string(serial) + "_" + n; }
  std::string wrapped(std::string_view code, std::set<std::string>* names) const {
    *names = locals;
    assigned_locals(code, names);
    if (names->empty()) return std::string(code);
    std::string pre, post;
    for (const std::string& n : *names) {
      pre += n + " = " + local_global(n) + "; ";
      post += local_global(n) + " = " + n + "; ";
    }
    // one line of prelude, so the snippet's lines keep their numbers
    return pre + "begin; " + std::string(code) + "\nensure; " + post + "end";
  }

  Var eval(std::string_view src) override {
    std::set<std::string> names;
    const std::string code = wrapped(src, &names);
    mrb_value r = mrb_load_nstring_cxt(mrb, code.c_str(), code.size(), E.cxt);
    // a snippet that did not parse assigned nothing; one that ran (or raised) has its locals from now on
    if (!mrb->exc || std::strcmp(mrb_obj_classname(mrb, mrb->exc->v), "SyntaxError") != 0) locals = names;
    if (mrb->exc) {
      mrb_value exc = mrb->exc->v;
      Roots keep;
      keep.add(exc);
      nfcx_set_exc(mrb, mrb_nil_value());
      throw_for_exception(exc);
    }
    note_globals(src);
    return decode(r);
  }

  // The local variables CODE assigns (`name = ...`, `name += ...`, `name ||= ...`), outside strings and comments; not
  // `obj.name =`, `@name =`, `$name =`, `Const =`, comparisons, or the parameters of a `def` line.
  static void assigned_locals(std::string_view code, std::set<std::string>* out) {
    static const char* const keywords[] = {"alias", "and", "begin", "break", "case", "class", "def", "defined", "do",
                                           "else", "elsif", "end", "ensure", "false", "for", "if", "in", "module",
                                           "next", "nil", "not", "or", "redo", "rescue", "retry", "return", "self",
                                           "super", "then", "true", "undef", "unless", "until", "when", "while", "yield"};
    const std::size_t n = code.size();
    std::size_t k = 0;
    std::string prev_word;
    while (k < n) {
      const char c = code[k];
      if (c == '#') {  // a comment
        while (k < n && code[k] != '\n') ++k;
        continue;
      }
      if (c == '\'' || c == '"' || c == '`') {  // a string (the inside of an interpolation is skipped with it)
        for (++k; k < n && code[k] != c; ++k)
          if (code[k] == '\\') ++k;
        ++k;
        continue;
      }
      if (std::isalpha(static_cast<unsigned char>(c)) || c == '_') {
        std::size_t e = k;
        while (e < n && (std::isalnum(static_cast<unsigned char>(code[e])) || code[e] == '_')) ++e;
        if (e < n && (code[e] == '?' || code[e] == '!')) {  // a method name
          prev_word.clear();
          k = e + 1;
          continue;
        }
        std::string word(code.substr(k, e - k));
        std::size_t b = k;
        while (b > 0 && (code[b - 1] == ' ' || code[b - 1] == '\t')) --b;
        const char before = b > 0 ? code[b - 1] : '\n';
        std::size_t a = e;
        while (a < n && (code[a] == ' ' || code[a] == '\t')) ++a;
        bool assign = false;
        if (a < n && code[a] == '=') {
          assign = a + 1 >= n || (code[a + 1] != '=' && code[a + 1] != '~' && code[a + 1] != '>');
        } else if (a + 1 < n && std::strchr("+-*/%|&^", code[a]) && code[a + 1] == '=') {
          assign = true;
        } else if (a + 2 < n && std::strchr("|&*<>", code[a]) && code[a + 1] == code[a] && code[a + 2] == '=') {
          assign = true;
        }
        const bool local_name = std::islower(static_cast<unsigned char>(c)) || c == '_';
        bool keyword = false;
        for (const char* kw : keywords) keyword = keyword || word == kw;
        if (assign && local_name && !keyword && before != '.' && before != ':' && before != '@' && before != '$' &&
            prev_word != "def")
          out->insert(word);
        if (word == "def") {  // the name and the parameters of a method
          while (e < n && code[e] != '\n' && code[e] != ';') ++e;
        }
        prev_word = word;
        k = e;
        continue;
      }
      if (c == '$' || c == '@' || c == ':') {  // a global, an instance or class variable, a symbol: skip its name
        ++k;
        while (k < n && (code[k] == '@' || std::isalnum(static_cast<unsigned char>(code[k])) || code[k] == '_')) ++k;
        prev_word.clear();
        continue;
      }
      if (c != ' ' && c != '\t') prev_word.clear();
      ++k;
    }
  }

  // The names of the globals a snippet assigns (`$name =`, `$name +=`, ...), kept to clear when the language closes.
  void note_globals(std::string_view code) {
    for (std::size_t k = 0; k < code.size(); ++k) {
      if (code[k] != '$') continue;
      std::size_t e = k + 1;
      while (e < code.size() && (std::isalnum(static_cast<unsigned char>(code[e])) || code[e] == '_')) ++e;
      if (e == k + 1 || !(std::isalpha(static_cast<unsigned char>(code[k + 1])) || code[k + 1] == '_')) continue;
      std::string g(code.substr(k, e - k));
      if (g != "$stdout" && g != "$stderr" && g != "$stdin") globals.insert(g);
      k = e - 1;
    }
  }

  Var to_var(const Var& v) override { return deep_var(v, 0); }

  Var deep_var(const Var& v, int depth) {
    if (v.kind() != Var::Script || !v.handle()->lang || std::strcmp(v.handle()->lang->name(), "ruby") != 0) return v;
    mrb_value rv = static_cast<MHandle*>(v.handle())->v;
    if (hash_is_map(rv)) {
      if (depth > 100) throw ConversionError("nfcpoly: map nested too deeply (or cyclic)");
      long n = mrbbc_hash_size(&rv);
      std::vector<std::string> keys;
      std::vector<Var> vals;
      for (long k = 0; k < n; ++k) {
        mrb_value key, val;
        mrbbc_hash_key(&key, &rv, k);
        mrbbc_hash_val(&val, &rv, k);
        keys.push_back(mrbbc_tag(&key) == MRBBC_SYM ? std::string(mrbbc_sym_name(mrbbc_sym_index(&key))) : str_of(key));
        vals.push_back(deep_var(decode(val), depth + 1));
      }
      Var r = Var::map(std::move(keys), std::move(vals));
      r.set_src(this);
      return r;
    }
    if (mrbbc_tag(&rv) != MRBBC_ARY) return v;
    if (depth > 100) throw ConversionError("nfcpoly: array nested too deeply (or cyclic)");
    std::vector<Var> out;
    long n = mrbbc_ary_len(&rv);
    out.reserve(static_cast<std::size_t>(n));
    for (long k = 0; k < n; ++k) {
      mrb_value e;
      mrbbc_ary_elt(&e, &rv, k);
      out.push_back(deep_var(decode(e), depth + 1));
    }
    Var r = Var::array(std::move(out));
    r.set_src(this);
    return r;
  }

  Var call(const Var& target, const std::string& method, const std::vector<Var>& args) override {
    Roots argv;
    for (const Var& a : args) argv.add(encode(a));
    mrb_value self = encode(target);
    Roots keep;
    keep.add(self);
    // An empty name calls the value itself: a Proc answers `call`.
    mrb_value r;
    try {
      r = mrb_funcall_argv(mrb, self, mrb_intern_cstr(mrb, method.empty() ? "call" : method.c_str()),
                           static_cast<mrb_int>(argv.v.size()), argv.v.data());
    } catch (const nfcx_cxx_raise& e) {
      mrb_value exc = e.exc;
      keep.add(exc);
      throw_for_exception(exc);
    }
    return decode(r);
  }

  std::string inspect(const Var& v) override {
    mrb_value x = encode(v);
    Roots keep;
    keep.add(x);
    return protected_string(x, "inspect");
  }
  std::string type_name(const Var& v) override {
    mrb_value x = encode(v);
    Roots keep;
    keep.add(x);
    // the value's class as Ruby answers it (the layer's mrb_class knows the layer's classes only: a Range is Object there)
    try {
      mrb_value c = mrb_funcall(mrb, x, "class", 0);
      if (mrbbc_tag(&c) == MRBBC_CLS) return mrbbc_class_name(&c);
    } catch (const nfcx_cxx_raise&) {
    }
    return mrb_obj_classname(mrb, x);
  }
  // A Hash whose keys are all Strings or Symbols ({"a" => 1}, {a: 1}).
  static bool hash_is_map(mrb_value h) {
    if (mrbbc_tag(&h) != MRBBC_HASH) return false;
    long n = mrbbc_hash_size(&h);
    for (long k = 0; k < n; ++k) {
      mrb_value key;
      mrbbc_hash_key(&key, &h, k);
      if (mrbbc_tag(&key) != MRBBC_STR && mrbbc_tag(&key) != MRBBC_SYM) return false;
    }
    return true;
  }
  bool is_map(const Var& v) override {
    if (v.kind() != Var::Script || !v.handle()->lang || std::strcmp(v.handle()->lang->name(), "ruby") != 0) return false;
    return hash_is_map(static_cast<MHandle*>(v.handle())->v);
  }
  bool is_array(const Var& v) override {
    if (v.kind() != Var::Script || !v.handle()->lang || std::strcmp(v.handle()->lang->name(), "ruby") != 0) return false;
    mrb_value x = static_cast<MHandle*>(v.handle())->v;
    return mrbbc_tag(&x) == MRBBC_ARY;
  }

  // ---- declarations ----
  void define_on(RClass* klass, const std::string& name, Callable* c, bool ctor) {
    mrb_value env[3] = {mrb_cptr_value(mrb, reinterpret_cast<void*>(serial)), mrb_cptr_value(mrb, c), mrb_bool_value(ctor)};
    RProc* p = mrb_proc_new_cfunc_with_env(mrb, trampoline, 3, env);
    mrb_method_t m;
    MRB_METHOD_FROM_PROC(m, p);
    mrb_define_method_raw(mrb, klass, mrb_intern_cstr(mrb, name.c_str()), m);
  }
  void define_fn(const std::string& name, Callable* c) override { define_on(mrb->kernel_module, name, c, false); }
  void define_value(const std::string& name, const Var& v) override {
    mrb_value val[2] = {mrb_cptr_value(mrb, reinterpret_cast<void*>(serial)), encode(v)};  // held by the method's proc
    RProc* p = mrb_proc_new_cfunc_with_env(mrb, value_trampoline, 2, val);
    mrb_method_t m;
    MRB_METHOD_FROM_PROC(m, p);
    mrb_define_method_raw(mrb, mrb->kernel_module, mrb_intern_cstr(mrb, name.c_str()), m);
  }
  void define_variable(const std::string& name, Callable* get, Callable* set) override {
    define_on(mrb->kernel_module, name, get, false);
    if (set) define_on(mrb->kernel_module, name + "=", set, false);
  }
  void class_define(ClassInfo* ci) override {
    MClass* mc = new MClass;  // kept for the process (see MClass)
    std::memset(&mc->type, 0, sizeof mc->type);
    mc->ci = ci;
    mc->serial = serial;
    mc->type.struct_name = ci->name.c_str();
    mc->type.dfree = wrapper_free;
    mc->klass = mrb_define_class(mrb, ci->name.c_str(), mrb->object_class);
    mc->klass_value = nfcx_class_value(mc->klass);
    mrbbc_gc_register(&mc->klass_value);
    MRB_SET_INSTANCE_TT(mc->klass, MRB_TT_CDATA);
    define_on(mc->klass, "initialize", nullptr, false);  // no constructor until class_ctor
    classes[ci] = mc;
  }
  void class_method(ClassInfo* ci, const std::string& name, Callable* c) override {
    define_on(classes[ci]->klass, name, c, false);
    // The Python-named operator methods are the operators of Ruby too ("Operators" in poly.md). Only `obj OP x`: Integer
    // and Float do not ask the other operand (no coerce), so `2 - obj` is a TypeError.
    static const char* const ops[][2] = {
        {"__add__", "+"},    {"__sub__", "-"},   {"__mul__", "*"},   {"__truediv__", "/"}, {"__mod__", "%"},
        {"__and__", "&"},    {"__or__", "|"},    {"__xor__", "^"},   {"__neg__", "-@"},    {"__lt__", "<"},
        {"__le__", "<="},    {"__gt__", ">"},    {"__ge__", ">="},   {"__eq__", "=="},     {"__ne__", "!="},
        {"__getitem__", "[]"}, {"__str__", "to_s"}, {"__repr__", "inspect"}};
    for (auto& op : ops)
      if (name == op[0]) define_on(classes[ci]->klass, op[1], c, false);
  }
  void class_prop(ClassInfo* ci, const std::string& name, Callable* get, Callable* set) override {
    define_on(classes[ci]->klass, name, get, false);
    if (set) define_on(classes[ci]->klass, name + "=", set, false);
  }
  void class_ctor(ClassInfo* ci, Callable* c) override { define_on(classes[ci]->klass, "initialize", c, true); }

  // ---- errors ----
  std::string protected_string(mrb_value self, const char* name) {
    try {
      mrb_value r = mrb_funcall(mrb, self, name, 0);
      return str_of(r);
    } catch (const nfcx_cxx_raise&) {
      return std::string();
    }
  }

  // The host side of an exception the interpreter handed back: the original C++ exception when the script carried one
  // out unrescued, else ScriptError (SyntaxError for a parse failure). Never returns.
  [[noreturn]] void throw_for_exception(mrb_value exc) {
    if (mrbbc_tag(&exc) == MRBBC_OBJ) {
      mrb_value h;
      mrbbc_getiv(&h, &exc, kHostIvar);
      if (HostExc* he = static_cast<HostExc*>(mrbbc_foreign_data(&h, &host_exc_domain))) std::rethrow_exception(he->ep);
    }
    std::string cls = mrb_obj_classname(mrb, exc);
    std::string msg = protected_string(exc, "message");
    std::vector<std::string> bt;
    try {
      mrb_value b = mrb_funcall(mrb, exc, "backtrace", 0);
      if (mrbbc_tag(&b) == MRBBC_ARY) {
        for (long k = 0; k < mrbbc_ary_len(&b); ++k) {
          mrb_value line;
          mrbbc_ary_elt(&line, &b, k);
          if (mrbbc_tag(&line) == MRBBC_STR) bt.push_back(str_of(line));
        }
      }
    } catch (const nfcx_cxx_raise&) {
    }
    bool syntax = cls == "SyntaxError";
    set_last_exc(exc);
    raise_script_error(this, cls, msg, std::move(bt), syntax);
  }
};

// What the trampoline raises once the C++ handlers have finished: building script objects inside them could itself raise.
struct Pending {
  enum Kind { None, Existing, Plain, Host } kind = None;
  std::string cls, msg;
  std::exception_ptr host;
};

[[noreturn]] void raise_pending(RubyLang* L, Pending& p) {
  if (p.kind == Pending::Existing) throw nfcx_cxx_raise(L->last_exc);
  if (p.kind == Pending::Host) {
    mrb_value exc = new_exception(L->E.host_error_class, p.msg);
    Roots keep;
    keep.add(exc);
    mrb_value d;
    mrbbc_foreign_new(&d, &host_exc_domain, new HostExc{p.host}, host_exc_release);
    mrbbc_setiv(&exc, kHostIvar, &d);
    throw nfcx_cxx_raise(exc);
  }
  raise_class(p.cls.c_str(), p.msg);
}

// The method of a bound function: its environment is the language's serial, the Callable and whether it is a constructor.
// It runs as C++ code (the layer's method hook catches what it throws and raises it in the script).
mrb_value trampoline(mrb_state* mrb, mrb_value self) {
  RubyLang* L = lang_by_serial(static_cast<unsigned long>(mrb_integer(mrb_proc_cfunc_env_get(mrb, 0))));
  Callable* c = reinterpret_cast<Callable*>(static_cast<intptr_t>(mrb_integer(mrb_proc_cfunc_env_get(mrb, 1))));
  bool ctor = mrb_test(mrb_proc_cfunc_env_get(mrb, 2));
  if (!L) raise_class("NoMethodError", "a method bound by an nfcpoly::Context that is gone");
  if (!c) raise_class("NoMethodError", std::string(mrb_obj_classname(mrb, self)) + " has no constructor (ClassBuilder::ctor)");
  mrb_int argc = mrb_get_argc(mrb);
  if (!arity_fits(c, static_cast<long>(argc))) raise_class("ArgumentError", arity_message(c, static_cast<long>(argc)));
  Pending pend;
  mrb_value result = mrb_nil_value();
  try {
    std::vector<Var> args;
    args.reserve(static_cast<std::size_t>(argc));
    const mrb_value* argv = mrb_get_argv(mrb);
    for (mrb_int k = 0; k < argc; ++k) args.push_back(L->decode(argv[k]));
    arity_pad(c, args);
    if (ctor) {
      MClass* mc = L->bound_class_of(self);
      if (mrbbc_tag(&self) != MRBBC_OBJ) throw ConversionError("nfcpoly: initialize on a non-bound object");
      if (mc && DATA_PTR(self)) throw ConversionError("nfcpoly: the object is already initialised");
      Var r = c->invoke(nullptr, args.data());  // a new object the script owns
      auto it = L->classes.find(r.ci());
      Wrapper* w = new Wrapper{r.ptr(), r.owned()};
      if (w->own) owned_ref(w->own);
      mrb_data_init(self, w, &it->second->type);
      result = self;
    } else {
      Var selfv;
      const Var* sp = nullptr;
      if (c->wants_self()) {
        selfv = L->decode(self);
        sp = &selfv;
      }
      Var r = c->invoke(sp, args.data());
      result = L->encode(r);
    }
  } catch (const nfcx_cxx_raise&) {
    throw;  // a script raise passing through on its way to a script handler
  } catch (const ScriptError& e) {
    if (e.owner() == L && e.serial() == L->exc_serial) {
      pend.kind = Pending::Existing;  // the script exception this came from: raise that very object again
    } else {
      pend.kind = Pending::Plain;
      pend.cls = "RuntimeError";
      pend.msg = e.what();
    }
  } catch (const ConversionError& e) {
    pend.kind = Pending::Plain;
    pend.cls = "TypeError";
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
  if (pend.kind != Pending::None) raise_pending(L, pend);
  return result;
}

mrb_value value_trampoline(mrb_state* mrb, mrb_value) {
  if (!lang_by_serial(static_cast<unsigned long>(mrb_integer(mrb_proc_cfunc_env_get(mrb, 0)))))
    raise_class("NoMethodError", "a value bound by an nfcpoly::Context that is gone");
  return mrb_proc_cfunc_env_get(mrb, 1);
}

std::unique_ptr<Lang> make_ruby(Impl* impl) { return std::unique_ptr<Lang>(new RubyLang(impl)); }
LangRegistrar registrar("ruby", "mruby", nullptr, &make_ruby);

}  // namespace
}  // namespace detail

mrb_state* mruby_state(Context& ctx) {
  return static_cast<detail::RubyLang*>(detail::get_lang(ctx.impl(), "ruby"))->mrb;
}

mrb_value mruby_raw(const Value& v) {
  const detail::Var& var = v.var();
  detail::Impl* impl = detail::impl_for(var);  // throws if the Value has no live interpreter
  (void)impl;
  detail::Lang* l = var.kind() == detail::Var::Script ? var.handle()->lang : var.src();
  if (std::strcmp(l->name(), "ruby") != 0) throw Error("nfcpoly: mruby_raw of a value from another language");
  detail::RubyLang* rl = static_cast<detail::RubyLang*>(l);
  if (var.kind() == detail::Var::Script) return static_cast<detail::MHandle*>(var.handle())->v;
  return rl->encode(var);
}

}  // namespace nfcpoly
