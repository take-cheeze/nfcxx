// nfcpoly "nix" backend: Nix expressions on nfcast-nix (lib/ast/nix). See docs/notes/poly.md, "Nix".
//
// Nix has no statements and changes nothing, and it evaluates what is asked for and no more. The binding follows that:
//   - eval gives the value of an expression, evaluated as far as its outermost form: an element or attribute is evaluated
//     when the host reads it (Lang::to_var), and one that nobody reads never is. "a = 1; b = 2;" defines names for later
//     evals, as a line of `nix repl` does;
//   - a bound function takes its arguments one after the other (f a b), each evaluated before the call; one that has no
//     parameters takes an argument that it ignores (f null);
//   - an object of a bound class is a set: a property is an attribute that is read when it is first asked for, a method an
//     attribute that is a function. A bound variable, and a property of a bound object, is read once in an evaluation, when it
//     is first asked for. Neither can be assigned to: there is no assignment.
// The engine is C++, so what a bound function throws goes through it as it is, and comes out of eval unchanged; tryEval does
// not catch it. A Nix error is a ScriptError of class EvalError, or ThrownError for throw and assert.
#include "nfcpoly_nix.hpp"

#include <climits>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <unordered_map>

#include <unistd.h>

#include "nfcast_nix_impl.hpp"
#include "nfcpoly_lang.hpp"

namespace nfcpoly {
namespace detail {

namespace {

namespace nix = nfcast::nix;

// An error with a class of its own: what a binding, not the program, found wrong.
struct NamedError : nix::EvalError {
  std::string cls;
  NamedError(std::string c, const std::string& m, nix::Pos p) : nix::EvalError(m, p), cls(std::move(c)) {}
};

struct NHandle : Handle {
  nix::Root v;  // evaluated
  NHandle(Lang* l, Impl* i, nix::Value* x) : Handle(l, i), v(x) {}
  void orphan() override { v = nullptr; }
};

struct NixHost : nix::Host {
  std::function<void()> on_marked;
  void marked() override { on_marked(); }
};

struct NixLang : Lang {
  NixHost host;
  nix::State S;
  struct Global {
    nix::Root v;  // null: a live variable or an object, which each evaluation gets anew from GET
    nix::Root get;
  };
  std::map<std::string, Global> globals;
  nix::StaticEnv* names = nullptr;                          // of the globals; null when there are new ones
  std::unordered_map<std::string, nix::Expr*> parsed;       // the code that was evaluated with NAMES: a host often repeats it
  std::unordered_map<const nix::Attrs*, Var> objs;          // the sets that stand for objects, as long as Nix has them
  std::vector<Var> gone;                                    // of those it no longer has
  int running = 0;                                          // the evaluations, one in the other
  std::unordered_map<Callable*, nix::Root> prims;           // a built-in function for each callable
  std::set<ClassInfo*> defined;
  std::unique_ptr<nix::EvalError> last_err;                 // the one that the host got last, for a bound function that lets it pass
  bool last_catchable = false;

  explicit NixLang(Impl* i) : Lang(i), S(host) {
    nix::Enter in(S);
    host.on_marked = [this] {
      for (auto o = objs.begin(); o != objs.end();) {
        if (S.alive(o->first)) {
          ++o;
          continue;
        }
        gone.push_back(std::move(o->second));
        o = objs.erase(o);
      }
    };
    S.collectAfter(std::size_t{8} << 20);
    nix::setBuiltins();
  }
  // Lets go of what was collected. That may run destructors, so it waits for a place where the host's code runs anyway: a call
  // of a bound function, or the end of the evaluation.
  void release() {
    std::vector<Var> g;
    g.swap(gone);
  }
  const char* name() const override { return "nix"; }

  // The interpreter is this thread's own, and keeps to the thread's stack, while it runs.
  struct In {
    nix::Enter enter;
    nix::StackLimit limit;
    explicit In(nix::State& s) : enter(s) {}
  };

  // ---- errors ----
  [[noreturn]] void raise(const nix::EvalError& e, bool catchable, bool syntax = false) {
    std::string cls = catchable ? "ThrownError" : "EvalError";
    if (auto* n = dynamic_cast<const NamedError*>(&e)) cls = n->cls;
    if (syntax) cls = "SyntaxError";
    std::vector<std::string> bt;
    if (e.pos) bt.push_back(nix::posStr(e.pos));
    for (const std::string& t : e.trace) bt.push_back(t);
    last_err.reset(new nix::EvalError(e));
    last_catchable = catchable;
    raise_script_error(this, cls, e.what(), std::move(bt), syntax);
  }
  template <class F>
  auto guarded(F&& f) {
    struct Run {
      NixLang& l;
      explicit Run(NixLang& x) : l(x) { ++l.running; }
      ~Run() {
        if (--l.running == 0) l.release();
      }
    } run(*this);
    In in(S);
    try {
      return f();
    } catch (const nix::CatchableError& e) {
      raise(e, true);
    } catch (const nix::EvalError& e) {
      raise(e, false);
    } catch (const nix::Error& e) {
      raise(nix::EvalError(e.what()), false);
    }
  }

  // ---- values ----
  Var handle_of(const nix::Value& v) {
    nix::Value* p = nix::newValue();
    *p = v;
    return Var::script(new NHandle(this, impl, p));
  }
  Var decode(const nix::Value& v) {  // shallow; V is evaluated
    Var r;
    switch (v.tag()) {
      case nix::tInt: r = Var::integer(v.i); break;
      case nix::tFloat: r = Var::real(v.d); break;
      case nix::tBool: r = Var::boolean(v.i != 0); break;
      case nix::tNull: break;
      case nix::tString:
      case nix::tPath: r = Var::string(std::string(v.sv())); break;
      case nix::tAttrs: {
        auto o = objs.find(v.at);
        r = o == objs.end() ? handle_of(v) : o->second;
        break;
      }
      default: r = handle_of(v); break;
    }
    r.set_src(this);
    return r;
  }

  void push(const Var& v, nix::Value& o) {
    switch (v.kind()) {
      case Var::Nil: return o.mkNull();
      case Var::Bool: return o.mkBool(v.b());
      case Var::Int: return o.mkInt(v.i());
      case Var::Float: return o.mkFloat(v.d());
      case Var::Str: return o.mkStr(v.s());
      case Var::Arr: {
        const std::size_t n = v.a().size();
        nix::Value** l = nix::allocList(n);
        for (std::size_t k = 0; k < n; ++k) push(v.a()[k], *(l[k] = nix::newValue()));
        return o.mkList(l, n);
      }
      case Var::Map: {
        nix::AttrsBuilder b;
        for (std::size_t k = v.a().size(); k-- > 0;) push(v.a()[k], b.add(v.keys()[k]));  // of equal keys the last counts
        return b.into(o);
      }
      case Var::Obj: return push_object(v, o);
      case Var::Script: {
        Handle* h = v.handle();
        if (!h->lang) throw ConversionError("nfcpoly: a script value whose interpreter is gone");
        if (h->lang == this) {
          o = *static_cast<NHandle*>(h)->v;
          return;
        }
        Var d = h->lang->to_var(v);  // from another language: by copy where it can be
        if (d.kind() == Var::Script)
          throw ConversionError(std::string("nfcpoly: a ") + h->lang->name() + " value cannot be passed to nix");
        return push(d, o);
      }
    }
  }

  void push_object(const Var& v, nix::Value& o) {
    ClassInfo* ci = v.ci();
    if (defined.find(ci) == defined.end()) throw ConversionError("nfcpoly: class " + ci->name + " is not defined in nix");
    nix::Value* self = nix::newValue();
    nix::AttrsBuilder b;
    for (const ClassInfo::Prop& p : ci->props) b.add(p.name).mkApp(prim(p.get, ci->name + "." + p.name, true, false), self);
    for (auto& m : ci->methods) b.add(m.first).set(nix::tPrimOpApp, prim(m.second, ci->name + "." + m.first, true), self);
    b.into(*self);
    objs.emplace(self->at, v);
    o = *self;
  }

  // C as a function of Nix, and when it has no parameters, one that IGNORES an argument. SELF: the first is the object.
  nix::Value* prim(Callable* c, const std::string& name, bool self = false, bool ignores = true) {
    nix::Root& r = prims[c];
    if (r) return r;
    const int n = c->arity(), first = self ? 1 : 0;
    nix::Value* v = nix::newValue();
    r = v;
    auto call = [this, c, n, first](nix::Value** a, nix::Pos p, nix::Value& o) { run_callable(c, first ? a[0] : nullptr, a + first, n, p, o); };
    v->set(nix::tPrimOp, nullptr, new nix::PrimOp(name, first + (n == 0 && ignores ? 1 : n), call));
    return v;
  }

  void run_callable(Callable* c, nix::Value* self, nix::Value** a, int n, nix::Pos p, nix::Value& o) {
    if (!gone.empty()) release();
    Var selfv;
    if (self) {
      nix::force(*self, p);
      selfv = decode(*self);
    }
    std::vector<Var> args;
    args.reserve(static_cast<std::size_t>(n));
    for (int k = 0; k < n; ++k) {
      nix::force(*a[k], p);
      args.push_back(decode(*a[k]));
    }
    try {
      push(c->invoke(self ? &selfv : nullptr, args.data()), o);
    } catch (const ConversionError& e) {
      throw NamedError("TypeError", e.what(), p);
    } catch (const ScriptError& e) {
      if (e.owner() != this || e.serial() != exc_serial || !last_err) throw;
      // a Nix error that went through the host: here again it is what it was
      if (last_catchable) throw nix::CatchableError(e.message(), last_err->pos);
      throw NamedError(e.class_name(), e.message(), last_err->pos);
    }
  }

  // ---- the globals ----
  nix::Env* scope() {
    if (!names) {
      names = new nix::StaticEnv;
      names->up = nix::baseStatic();
      uint32_t n = 0;
      for (auto& g : globals) names->vars.push_back({nix::intern(g.first), n++});
      names->sort();
      parsed.clear();
    }
    nix::Env* e = nix::allocEnv(globals.size());
    e->up = nix::baseEnv();
    uint32_t n = 0;
    for (auto& g : globals) {
      nix::Value* v = g.second.v;
      if (!v) (v = nix::newValue())->mkApp(g.second.get, nix::newValue());  // read when this evaluation asks for it, and once
      e->v[n++] = v;
    }
    return e;
  }
  void define(const std::string& n, nix::Value* v, nix::Value* get) {
    if (globals.find(n) == globals.end()) names = nullptr;
    globals[n] = Global{v, get};
  }

  // ---- Lang ----
  Var eval(std::string_view code) override {
    return guarded([&]() -> Var {
      const std::string text(code);
      nix::Env* env = scope();
      auto known = parsed.find(text);
      nix::Expr* e = known == parsed.end() ? nullptr : known->second;
      if (!e) {
        const std::string dir = cwd();
        try {
          e = nix::parseNix(text, "", dir, names);
        } catch (const nix::EvalError& x) {
          if (nix::startsWith(x.what(), "undefined variable")) throw;
          bool binds = false;
          nix::Expr* l = nullptr;
          try {
            l = nix::parseLine(text, dir, names, binds);
          } catch (const nix::EvalError& y) {
            if (nix::startsWith(y.what(), "undefined variable")) throw;
          }
          if (!l || !binds) raise(x, false, true);
          nix::Value v;
          l->eval(env, v);
          for (std::uint32_t k = 0; k < v.at->n; ++k) define(nix::symName(v.at->a[k].name), v.at->a[k].v, nullptr);
          return Var();
        }
        parsed.emplace(text, e);
      }
      nix::Value v;
      e->eval(env, v);
      nix::force(v);
      return decode(v);
    });
  }
  static std::string cwd() {
    char buf[PATH_MAX];
    return ::getcwd(buf, sizeof buf) ? buf : "/";
  }

  static nix::Value* mine(const Var& v, const Lang* l) {
    return v.kind() == Var::Script && v.handle()->lang == l ? static_cast<NHandle*>(v.handle())->v.v : nullptr;
  }
  Var to_var(const Var& v) override {
    nix::Value* x = mine(v, this);
    if (!x || x->isFn()) return v;
    return guarded([&] { return deep_var(*x, 0); });
  }
  static bool is_plain_set(const nix::Value& v) { return v.tag() == nix::tAttrs && !v.at->find(nix::kFunctor); }
  Var deep_var(nix::Value& v, int depth) {
    if (depth > 100) throw ConversionError("nfcpoly: a value nested too deeply (or without end)");
    nix::force(v);
    Var r = decode(v);
    if (r.kind() != Var::Script) return r;
    if (v.tag() == nix::tList) {
      std::vector<Var> out;
      out.reserve(v.size());
      for (std::size_t k = 0; k < v.size(); ++k) out.push_back(deep_var(*v.l[k], depth + 1));
      r = Var::array(std::move(out));
    } else if (is_plain_set(v)) {
      std::vector<std::string> keys;
      std::vector<Var> vals;
      for (const nix::Attr* a : v.at->sorted()) {
        keys.push_back(nix::symName(a->name));
        vals.push_back(deep_var(*a->v, depth + 1));
      }
      r = Var::map(std::move(keys), std::move(vals));
    }
    r.set_src(this);
    return r;
  }

  Var call(const Var& target, const std::string& method, const std::vector<Var>& args) override {
    return guarded([&]() -> Var {
      nix::Value f, out;
      push(target, f);
      if (!method.empty()) {
        const nix::Attr* a = f.tag() == nix::tAttrs ? f.at->find(nix::intern(method)) : nullptr;
        if (!a) throw NamedError("NoMethodError", "no attribute '" + method + "' in " + nix::typeName(f), 0);
        nix::force(*a->v, a->pos);
        f = *a->v;
        if (args.empty() && !f.isFn()) return decode(f);  // an attribute that is no function: its value
      }
      nix::Values argv;
      for (const Var& v : args) push(v, *argv.emplace_back(nix::newValue()));
      if (args.empty()) argv.emplace_back(nix::newValue())->mkNull();  // for a function that ignores it
      nix::callFn(f, argv.size(), argv.data(), out, 0);
      return decode(out);
    });
  }

  std::string inspect(const Var& v) override {
    In in(S);
    nix::Value x;
    push(v, x);
    const int was = S.maxDepth;
    S.maxDepth = S.callDepth + 200;
    try {
      nix::forceDeep(x);
    } catch (const nix::Error&) {  // it is shown as far as it is evaluated
    } catch (...) {
      S.maxDepth = was;
      throw;
    }
    S.maxDepth = was;
    return nix::printValue(x);
  }
  std::string type_name(const Var& v) override {
    if (v.kind() == Var::Obj) return v.ci()->name;
    In in(S);
    nix::Value x;
    push(v, x);
    return nix::typeName(x, false);
  }
  bool is_array(const Var& v) override {
    nix::Value* x = mine(v, this);
    return x && x->tag() == nix::tList;
  }
  bool is_map(const Var& v) override {
    nix::Value* x = mine(v, this);
    return x && is_plain_set(*x);
  }

  // ---- declarations ----
  void define_fn(const std::string& name, Callable* c) override {
    nix::Enter in(S);
    define(name, prim(c, name), nullptr);
  }
  static bool has_object(const Var& v) {
    if (v.kind() == Var::Obj) return true;
    for (const Var& e : v.a())
      if (has_object(e)) return true;
    return false;
  }
  void define_value(const std::string& name, const Var& v) override {
    In in(S);
    nix::Value* x = nix::newValue();
    push(v, *x);
    if (!has_object(v)) return define(name, x, nullptr);
    nix::Value* get = nix::newValue();  // a set for an object remembers what was read of it
    get->set(nix::tPrimOp, nullptr, new nix::PrimOp(name, 1, [this, v](nix::Value**, nix::Pos, nix::Value& o) { push(v, o); }));
    define(name, nullptr, get);
  }
  void define_variable(const std::string& name, Callable* get, Callable*) override {
    nix::Enter in(S);
    define(name, nullptr, prim(get, name));
  }
  void class_define(ClassInfo* ci) override { defined.insert(ci); }
  void class_method(ClassInfo*, const std::string&, Callable*) override {}  // looked up in ClassInfo when an object is passed
  void class_prop(ClassInfo*, const std::string&, Callable*, Callable*) override {}
  void class_ctor(ClassInfo* ci, Callable* c) override { define_fn(ci->name, c); }
};

std::unique_ptr<Lang> make_nix(Impl* impl) { return std::unique_ptr<Lang>(new NixLang(impl)); }
LangRegistrar registrar("nix", nullptr, nullptr, &make_nix);

NixLang* nix_lang(Impl* impl) { return static_cast<NixLang*>(get_lang(impl, "nix")); }

}  // namespace
}  // namespace detail

nfcast::nix::State& nix_state(Context& ctx) { return detail::nix_lang(ctx.impl())->S; }

void nix_collect(Context& ctx) {
  auto* n = detail::nix_lang(ctx.impl());
  {
    nfcast::nix::Enter in(n->S);
    n->S.collect();
  }
  n->release();
}

nfcast::nix::Value& nix_value(const Value& v) {
  const detail::Var& var = v.var();
  detail::Lang* l = var.kind() == detail::Var::Script ? var.handle()->lang : var.src();
  if (!l) throw Error("nfcpoly: the Value has no live interpreter");
  if (std::strcmp(l->name(), "nix") != 0) throw Error("nfcpoly: nix_value of a value from another language");
  auto* n = static_cast<detail::NixLang*>(l);
  nfcast::nix::Enter in(n->S);
  if (var.kind() == detail::Var::Script) return *static_cast<detail::NHandle*>(var.handle())->v.v;
  nfcast::nix::Value* x = nfcast::nix::newValue();
  n->push(var, *x);
  return *x;
}

Value nix_wrap(Context& ctx, nfcast::nix::Value& v) {
  auto* n = detail::nix_lang(ctx.impl());
  return Value(n->guarded([&] {
    nfcast::nix::force(v);
    return n->decode(v);
  }));
}

}  // namespace nfcpoly
