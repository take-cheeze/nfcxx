// nfcpoly "cmake" backend: CMake scripts on nfcast-cmake (lib/ast/cmake). See docs/notes/poly.md, "CMake".
//
// Every CMake value is a string, so the binding follows CMake's own conventions:
//   - a script value comes to the host as a string (a list is its ';'-joined text); the host's values go to CMake as text:
//     TRUE/FALSE, decimal numbers, arrays as lists (a ';' inside an element escaped as "\;"); maps are refused;
//   - a bound function is a command whose first argument names the variable that receives the result (none when the C++
//     function returns void): scale(out 2.0). Arguments are converted to the C++ parameter types (a number from its text,
//     a bool from CMake's true/false constants, a vector from a list);
//   - an object of a bound class is a handle string "nfcpoly:Class:N" held in a table of the context; the commands
//     nfcpoly(CALL out obj method args...), nfcpoly(GET out obj prop), nfcpoly(SET obj prop value), nfcpoly(CLASS out obj)
//     and nfcpoly(RELEASE obj...) use it, and Class(out args...) constructs one;
//   - nfcpoly(EVAL out language code) evaluates CODE in another language of the context;
//   - eval runs the code as commands in the top directory scope; its value is what it returns with return(PROPAGATE ...)
//     (nil for nothing, the value for one variable, a map for several). Code that is not a sequence of commands is taken as
//     one argument list and evaluated: "${A}-${B}" gives that string.
// A script error is ScriptError with class CMakeError; a host exception a bound function threw comes back unchanged. A bound
// function is a host command to the dependency graph (nfcast_cmake.hpp): it runs once everything before it is done.
#include "nfcpoly_cmake.hpp"

#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>

#include "nfcast_cmake_impl.hpp"
#include "nfcpoly_lang.hpp"

namespace nfcpoly {
namespace detail {

namespace {

using nfcast::cmake::Call;
using nfcast::cmake::Reply;
using nfcast::cmake::Result;
using CState = nfcast::cmake::State;

std::string real_text(double d) {
  char buf[64];
  for (int p = 15; p <= 17; ++p) {
    std::snprintf(buf, sizeof buf, "%.*g", p, d);
    if (std::strtod(buf, nullptr) == d) break;
  }
  std::string s = buf;
  if (s.find_first_of(".eEn") == std::string::npos) s += ".0";  // keep it a float in the text: 2.0, not 2
  return s;
}

bool full_int(const std::string& s, long long& out) {
  if (s.empty()) return false;
  char* e = nullptr;
  errno = 0;
  out = std::strtoll(s.c_str(), &e, 10);
  return *e == '\0' && errno == 0 && !std::isspace(static_cast<unsigned char>(s[0]));
}
bool full_real(const std::string& s, double& out) {
  if (s.empty() || std::isspace(static_cast<unsigned char>(s[0]))) return false;
  char* e = nullptr;
  out = std::strtod(s.c_str(), &e);
  return *e == '\0';
}

// "name(" first (after blanks and comments): command syntax, whose parse error is the answer
bool looks_like_command(const std::string& s) {
  std::size_t p = 0;
  for (;;) {
    while (p < s.size() && std::isspace(static_cast<unsigned char>(s[p]))) ++p;
    if (p < s.size() && s[p] == '#') {
      while (p < s.size() && s[p] != '\n') ++p;
      continue;
    }
    break;
  }
  if (p >= s.size() || !(std::isalpha(static_cast<unsigned char>(s[p])) || s[p] == '_')) return false;
  while (p < s.size() && (std::isalnum(static_cast<unsigned char>(s[p])) || s[p] == '_')) ++p;
  while (p < s.size() && (s[p] == ' ' || s[p] == '\t')) ++p;
  return p < s.size() && s[p] == '(';
}

struct CMakeLang : Lang {
  std::unique_ptr<CState> S;
  // objects the scripts hold, by handle number
  std::map<unsigned long long, Var> objs;
  std::map<const void*, unsigned long long> by_ptr;
  unsigned long long next_obj = 1;
  // a host exception a bound function threw, and the error text it became
  std::exception_ptr host_exc;
  std::string host_msg;
  int depth = 0;

  explicit CMakeLang(Impl* i) : Lang(i), S(new CState()) {
    // errors become ScriptError: do not print them too
    S->on_message = [](nfcast::cmake::MessageLevel lv, const std::string& text) {
      using L = nfcast::cmake::MessageLevel;
      if (lv == L::FatalError || lv == L::SendError || lv == L::Verbose || lv == L::Debug || lv == L::Trace) return;
      bool out = lv == L::Status || lv == L::CheckStart || lv == L::CheckPass || lv == L::CheckFail;
      std::fflush(out ? stderr : stdout);
      std::fwrite(text.data(), 1, text.size(), out ? stdout : stderr);
      std::fflush(out ? stdout : stderr);
    };
    S->def_command("nfcpoly", [this](Call& c) { return nfcpoly_cmd(c); });
  }
  ~CMakeLang() override {
    S.reset();
    objs.clear();
  }
  const char* name() const override { return "cmake"; }

  // ---- values ----
  std::string push(const Var& v) {
    switch (v.kind()) {
      case Var::Nil: return std::string();
      case Var::Bool: return v.b() ? "TRUE" : "FALSE";
      case Var::Int: return std::to_string(v.i());
      case Var::Float: return real_text(v.d());
      case Var::Str: return v.s();
      case Var::Arr: {
        std::vector<std::string> items;
        for (const Var& e : v.a()) items.push_back(push(e));
        return CState::join_list(items);
      }
      case Var::Map: throw ConversionError("nfcpoly: a map cannot be passed to cmake (CMake has no maps)");
      case Var::Obj: {
        auto it = by_ptr.find(v.ptr());
        unsigned long long id;
        if (it != by_ptr.end() && objs.count(it->second) && objs[it->second].ci() == v.ci()) {
          id = it->second;
        } else {
          id = next_obj++;
          objs[id] = v;
          by_ptr[v.ptr()] = id;
        }
        return "nfcpoly:" + v.ci()->name + ":" + std::to_string(id);
      }
      case Var::Script: {
        Handle* h = v.handle();
        if (!h->lang) throw ConversionError("nfcpoly: a script value whose interpreter is gone");
        Var d = h->lang->to_var(v);
        if (d.kind() == Var::Script)
          throw ConversionError(std::string("nfcpoly: a ") + h->lang->name() + " value cannot be passed to cmake");
        return push(d);
      }
    }
    return std::string();
  }

  const Var* object(const std::string& s) {
    if (s.compare(0, 8, "nfcpoly:") != 0) return nullptr;
    std::size_t c = s.rfind(':');
    auto it = objs.find(std::strtoull(s.c_str() + c + 1, nullptr, 10));
    return it == objs.end() ? nullptr : &it->second;
  }

  Var decode(const std::string& s) {
    if (const Var* o = object(s)) {
      Var r = *o;
      r.set_src(this);
      return r;
    }
    Var r = Var::string(s);
    r.set_src(this);
    return r;
  }

  // A command argument as the parameter type TD wants (TD null: guessed from the text).
  Var arg(const std::string& s, const TypeDesc* td) {
    if (!td || td->kind == TypeDesc::Any) {
      if (const Var* o = object(s)) return *o;
      long long i;
      if (full_int(s, i)) return Var::integer(i);
      double d;
      if (full_real(s, d) && s.find_first_of(".eE") != std::string::npos) return Var::real(d);
      return Var::string(s);
    }
    switch (td->kind) {
      case TypeDesc::Bool: {
        if (CState::is_true(s)) return Var::boolean(true);
        if (nfcast::cmake::is_off(s)) return Var::boolean(false);
        throw ConversionError("nfcpoly: expected a boolean (a CMake true or false constant), got \"" + s + "\"");
      }
      case TypeDesc::Int:
      case TypeDesc::UInt: {
        long long i;
        if (!full_int(s, i)) throw ConversionError("nfcpoly: expected an integer, got \"" + s + "\"");
        return Var::integer(i);
      }
      case TypeDesc::Float: {
        double d;
        if (!full_real(s, d)) throw ConversionError("nfcpoly: expected a number, got \"" + s + "\"");
        return Var::real(d);
      }
      case TypeDesc::Str: return Var::string(s);
      case TypeDesc::Class: {
        if (const Var* o = object(s)) return *o;
        throw ConversionError("nfcpoly: expected an object handle, got \"" + s + "\"");
      }
      case TypeDesc::Vec: {
        std::vector<Var> out;
        for (const std::string& e : CState::split_list(s, true)) out.push_back(arg(e, td->elem.empty() ? nullptr : &td->elem[0]));
        return Var::array(std::move(out));
      }
      case TypeDesc::Opt: return arg(s, td->elem.empty() ? nullptr : &td->elem[0]);
      default: return Var::string(s);
    }
  }

  // Calls C with the command's arguments from FIRST on (and SELF for a method); the result as CMake text.
  std::string run_callable(Callable* c, const Var* self, const std::vector<std::string>& in, std::size_t first) {
    Sig sig;
    bool typed = c->signature(sig);
    std::size_t off = typed && c->wants_self() ? 1 : 0;
    std::vector<std::string> a(in);
    // a list expands to several arguments: a last parameter that is a vector takes the rest of them
    if (typed && !sig.params.empty() && sig.params.back().kind == TypeDesc::Vec && c->arity() > 0 &&
        static_cast<long>(a.size() - first) > c->arity()) {
      std::size_t last = first + static_cast<std::size_t>(c->arity()) - 1;
      std::string joined;
      for (std::size_t k = last; k < a.size(); ++k) joined += (k > last ? ";" : "") + a[k];
      a.resize(last);
      a.push_back(joined);
    }
    long given = static_cast<long>(a.size() - first);
    if (!arity_fits(c, given)) throw ConversionError("ArgumentError: " + arity_message(c, given));
    std::vector<Var> args;
    for (std::size_t k = first; k < a.size(); ++k) {
      std::size_t p = k - first + off;
      args.push_back(arg(a[k], typed && p < sig.params.size() ? &sig.params[p] : nullptr));
    }
    arity_pad(c, args);
    Var r = c->invoke(self, args.data());
    return push(r);
  }

  // A host call from a command: C++ exceptions become the command's error.
  template <class F>
  Reply guarded(F&& f) {
    try {
      return f();
    } catch (const ScriptError& e) {
      if (e.owner() == this && e.serial() == exc_serial) return Reply::error(e.message());
      return Reply::error(e.what());
    } catch (const ConversionError& e) {
      std::string w = e.what();
      return Reply::error(w.compare(0, 14, "ArgumentError:") == 0 ? w : "TypeError: " + w);
    } catch (const std::exception& e) {
      host_exc = std::current_exception();
      host_msg = std::string("NfcPoly::HostError: ") + e.what();
      return Reply::error(host_msg);
    } catch (...) {
      host_exc = std::current_exception();
      host_msg = "NfcPoly::HostError: unknown C++ exception";
      return Reply::error(host_msg);
    }
  }

  // a bound function: fn([out] args...)
  Reply fn_cmd(Callable* c, Call& call) {
    return guarded([&]() {
      Sig sig;
      bool void_result = c->signature(sig) && sig.result.kind == TypeDesc::Void;
      const std::vector<std::string>& a = call.args();
      if (void_result) {
        run_callable(c, nullptr, a, 0);
        return Reply::ok();
      }
      if (a.empty()) return Reply::error(call.name() + "(<result-variable> <arg>...): no result variable");
      std::string r = run_callable(c, nullptr, a, 1);
      call.set(a[0], r);
      return Reply::ok();
    });
  }

  Reply nfcpoly_cmd(Call& call) {
    return guarded([&]() {
      const std::vector<std::string>& a = call.args();
      if (a.empty()) return Reply::error("nfcpoly(CALL|GET|SET|CLASS|RELEASE|EVAL ...)");
      const std::string& sub = a[0];
      auto obj = [&](std::size_t k) -> const Var& {
        const Var* o = k < a.size() ? object(a[k]) : nullptr;
        if (!o) throw ConversionError("nfcpoly: " + std::string(k < a.size() ? "\"" + a[k] + "\" is not" : "missing") + " an object handle");
        return *o;
      };
      if (sub == "CALL") {
        if (a.size() < 4) return Reply::error("nfcpoly(CALL <result-variable> <object> <method> <arg>...)");
        Var self = obj(2);
        ClassInfo* ci = self.ci();
        for (auto& m : ci->methods)
          if (m.first == a[3]) {
            call.set(a[1], run_callable(m.second, &self, a, 4));
            return Reply::ok();
          }
        for (auto& p : ci->props)
          if (p.name == a[3] && a.size() == 4) {
            call.set(a[1], push(p.get->invoke(&self, nullptr)));
            return Reply::ok();
          }
        return Reply::error("NoMethodError: undefined method '" + a[3] + "' for " + ci->name);
      }
      if (sub == "GET" || sub == "SET") {
        bool get = sub == "GET";
        if (a.size() != 4) return Reply::error(get ? "nfcpoly(GET <result-variable> <object> <property>)" : "nfcpoly(SET <object> <property> <value>)");
        Var self = obj(get ? 2 : 1);
        const std::string& pn = a[get ? 3 : 2];
        for (auto& p : self.ci()->props)
          if (p.name == pn) {
            if (get) {
              call.set(a[1], push(p.get->invoke(&self, nullptr)));
            } else {
              if (!p.set) return Reply::error("AttributeError: field " + pn + " of " + self.ci()->name + " is read-only");
              run_callable(p.set, &self, a, 3);
            }
            return Reply::ok();
          }
        return Reply::error("NoMethodError: no property '" + pn + "' in " + self.ci()->name);
      }
      if (sub == "CLASS") {
        if (a.size() != 3) return Reply::error("nfcpoly(CLASS <result-variable> <value>)");
        const Var* o = object(a[2]);
        call.set(a[1], o ? o->ci()->name : std::string("string"));
        return Reply::ok();
      }
      if (sub == "RELEASE") {
        for (std::size_t k = 1; k < a.size(); ++k) {
          const Var* o = object(a[k]);
          if (!o) continue;
          by_ptr.erase(o->ptr());
          objs.erase(std::strtoull(a[k].c_str() + a[k].rfind(':') + 1, nullptr, 10));
        }
        return Reply::ok();
      }
      if (sub == "EVAL") {
        if (a.size() < 4) return Reply::error("nfcpoly(EVAL <result-variable> <language> <code>...)");
        std::string code;
        for (std::size_t k = 3; k < a.size(); ++k) code += (k > 3 ? ";" : "") + a[k];
        Var r = deep(eval_in(impl, a[2], code));
        call.set(a[1], push(r));
        return Reply::ok();
      }
      return Reply::error("nfcpoly does not recognize sub-command " + sub);
    });
  }

  // ---- Lang ----
  Var result_var(const Result& r) {
    if (r.propagated.empty()) return Var();
    // the last write of each variable, in first-seen order
    std::vector<std::string> keys;
    std::map<std::string, std::optional<std::string>> last;
    for (auto& p : r.propagated) {
      if (!last.count(p.first)) keys.push_back(p.first);
      last[p.first] = p.second;
    }
    if (keys.size() == 1) {
      auto& v = last[keys[0]];
      Var out = v ? decode(*v) : Var();
      out.set_src(this);
      return out;
    }
    std::vector<Var> vals;
    for (auto& k : keys) vals.push_back(last[k] ? decode(*last[k]) : Var());
    Var m = Var::map(std::move(keys), std::move(vals));
    m.set_src(this);
    return m;
  }

  [[noreturn]] void raise(const Result& r) {
    if (host_exc && !host_msg.empty() && r.error.find(host_msg) != std::string::npos) {
      std::exception_ptr e = host_exc;
      host_exc = nullptr;
      host_msg.clear();
      std::rethrow_exception(e);
    }
    std::string msg = r.error;
    std::vector<std::string> bt;
    std::size_t c = msg.find(": ");
    if (c != std::string::npos && msg.compare(0, 1, "<") != 0) bt.push_back(msg.substr(0, c));
    else if (c != std::string::npos) bt.push_back(msg.substr(0, c));
    raise_script_error(this, "CMakeError", msg, bt, false);
  }

  Var finish(const Result& r) {
    if (r.status == Result::Waiting)
      raise_script_error(this, "CMakeError", "the script waits for a host command that suspended it (resume it through cmake_state)",
                         std::vector<std::string>(), false);
    if (!r.ok()) raise(r);
    return result_var(r);
  }

  struct Depth {
    CMakeLang* l;
    explicit Depth(CMakeLang* x) : l(x) {
      if (l->depth++ == 0) {
        l->host_exc = nullptr;
        l->host_msg.clear();
      }
    }
    ~Depth() { --l->depth; }
  };

  Var eval(std::string_view code) override {
    Depth d(this);
    std::string src(code);
    nfcast::cmake::Code parsed;
    std::string err;
    if (!nfcast::cmake::parse(src, "<eval>", parsed, err)) {
      std::vector<nfcast::cmake::Arg> args;
      if (looks_like_command(src) || !nfcast::cmake::parse_args(src, args)) raise_script_error(this, "SyntaxError", err, std::vector<std::string>(), true);
      // an argument list: evaluated in the top scope
      nfcast::cmake::Impl& I = *S->impl();
      std::vector<std::string> out;
      try {
        for (const nfcast::cmake::Arg& a : args) {
          if (a.kind == nfcast::cmake::Arg::Bracket) out.push_back(a.text);
          else if (a.kind == nfcast::cmake::Arg::Quoted) out.push_back(I.expand_text(nullptr, *I.top, a.text, true, 0));
          else
            for (std::string& e : CState::split_list(I.expand_text(nullptr, *I.top, a.text, false, 0))) out.push_back(e);
        }
      } catch (const nfcast::cmake::CmdError& e) {
        raise_script_error(this, "CMakeError", e.msg, std::vector<std::string>(), false);
      }
      std::string joined;
      for (std::size_t k = 0; k < out.size(); ++k) joined += (k ? ";" : "") + out[k];
      return decode(joined);
    }
    return finish(S->exec(src, "<eval>"));
  }

  Var to_var(const Var& v) override { return v; }

  Var call(const Var& target, const std::string& method, const std::vector<Var>& args) override {
    Depth d(this);
    if (target.kind() == Var::Obj) {
      for (auto& m : target.ci()->methods)
        if (m.first == method) {
          std::vector<Var> a = args;
          if (!arity_fits(m.second, static_cast<long>(a.size())))
            raise_script_error(this, "ArgumentError", arity_message(m.second, static_cast<long>(a.size())), {}, false);
          arity_pad(m.second, a);
          Var r = m.second->invoke(&target, a.data());
          if (r.kind() == Var::Obj || r.kind() == Var::Nil) return r;
          return decode(push(r));
        }
      raise_script_error(this, "NoMethodError", "undefined method '" + method + "' for " + target.ci()->name, {}, false);
    }
    if (target.kind() != Var::Str || !method.empty())
      raise_script_error(this, "NoMethodError", "a cmake value has no method '" + method + "' (call a command by its name: execute)", {}, false);
    std::vector<std::string> a;
    for (const Var& v : args) a.push_back(push(v));
    return finish(S->call(target.s(), a));
  }

  std::string inspect(const Var& v) override { return v.kind() == Var::Obj ? push(v) : push(v); }
  std::string type_name(const Var& v) override {
    if (v.kind() == Var::Obj) return v.ci()->name;
    if (v.kind() == Var::Nil) return "nil";
    return "string";
  }
  bool is_array(const Var&) override { return false; }

  // ---- declarations ----
  void define_fn(const std::string& name, Callable* c) override {
    S->def_command(name, [this, c](Call& call) { return fn_cmd(c, call); });
  }
  void define_value(const std::string& name, const Var& v) override {
    if (v.kind() == Var::Nil) S->unset(name);
    else S->set(name, push(v));
  }
  void define_variable(const std::string& name, Callable* get, Callable* set) override {
    std::function<void(const std::string&)> setter;
    if (set)
      setter = [this, set, name](const std::string& v) {
        std::vector<std::string> a{v};
        run_callable(set, nullptr, a, 0);
      };
    S->def_live(name, [this, get]() { return push(get->invoke(nullptr, nullptr)); }, setter);
  }
  void class_define(ClassInfo*) override {}
  void class_method(ClassInfo*, const std::string&, Callable*) override {}  // looked up in ClassInfo on each call
  void class_prop(ClassInfo*, const std::string&, Callable*, Callable*) override {}
  void class_ctor(ClassInfo* ci, Callable* c) override {
    S->def_command(ci->name, [this, c](Call& call) { return fn_cmd(c, call); });
  }
};

std::unique_ptr<Lang> make_cmake(Impl* impl) { return std::unique_ptr<Lang>(new CMakeLang(impl)); }
LangRegistrar registrar("cmake", nullptr, nullptr, &make_cmake);

}  // namespace
}  // namespace detail

nfcast::cmake::State& cmake_state(Context& ctx) {
  return *static_cast<detail::CMakeLang*>(detail::get_lang(ctx.impl(), "cmake"))->S;
}

}  // namespace nfcpoly
