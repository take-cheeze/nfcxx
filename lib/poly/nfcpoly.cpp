// nfcpoly language-neutral core. See nfcpoly.hpp, nfcpoly_lang.hpp and docs/notes/poly.md.
#include "nfcpoly_lang.hpp"
#include "../ffi/nfcffi_cdef.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <map>
#include <set>

namespace nfcpoly {
namespace detail {

namespace {

unsigned long g_serial = 0;  // script error objects handed to the host, numbered across all contexts

struct Registered {
  std::string name;
  LangFactory factory;
};
std::vector<Registered>& registry() {
  static std::vector<Registered> r;
  return r;
}
std::vector<std::pair<std::string, std::string>>& aliases() {  // alias -> canonical name
  static std::vector<std::pair<std::string, std::string>> a;
  return a;
}
std::set<Lang*>& live_langs() {
  static std::set<Lang*> s;
  return s;
}
std::map<const void*, std::string>& hints() {
  static std::map<const void*, std::string> m;
  return m;
}

bool ident_char(char c, bool first) {
  unsigned char u = static_cast<unsigned char>(c);
  return std::isalpha(u) || c == '_' || (!first && std::isdigit(u));
}

// The language a script value came from, if its interpreter is still running.
Lang* source_lang(const Var& v) {
  Lang* l = v.kind() == Var::Script ? v.handle()->lang : v.src();
  if (l && live_langs().count(l)) return l;
  return nullptr;
}

struct Event {  // everything declared to the context, replayed into each language when it starts
  enum Kind { Fn, Val, Variable, Class, Method, Prop, Ctor } kind;
  std::string name;
  Callable* c = nullptr;
  Callable* c2 = nullptr;
  ClassInfo* ci = nullptr;
  Var v;
  std::string only;  // Val: a script value that is not plain data is visible only in the language it came from
};

void apply(Lang* l, const Event& e) {
  if (!e.only.empty() && e.only != l->name()) return;
  switch (e.kind) {
    case Event::Fn: l->define_fn(e.name, e.c); break;
    case Event::Val: l->define_value(e.name, e.v); break;
    case Event::Variable: l->define_variable(e.name, e.c, e.c2); break;
    case Event::Class: l->class_define(e.ci); break;
    case Event::Method: l->class_method(e.ci, e.name, e.c); break;
    case Event::Prop: l->class_prop(e.ci, e.name, e.c, e.c2); break;
    case Event::Ctor: l->class_ctor(e.ci, e.c); break;
  }
}

}  // namespace

struct Impl {
  std::map<const void*, ClassInfo*> classes;  // never freed: a Var that outlives the context still points at its class
  std::vector<std::unique_ptr<Callable>> callables;
  std::vector<Event> events;
  std::vector<std::pair<std::string, std::unique_ptr<Lang>>> langs;  // started interpreters, by canonical name
  std::vector<std::shared_ptr<void>> keep;  // objects bound by reference that the context owns (the ffi module)
  Handle* handles = nullptr;  // every live Handle of this context
  ~Impl() {
    // Handles outlive the interpreters safely: they forget their script value, and only their memory remains.
    Handle* h = handles;
    handles = nullptr;
    while (h) {
      Handle* n = h->next;
      h->orphan();
      h->lang = nullptr;
      h->impl = nullptr;
      h->prev = h->next = nullptr;
      h = n;
    }
    langs.clear();  // closes the interpreters; the finalizers of script-owned objects run here
  }
  void record(Event e) {
    events.push_back(std::move(e));
    try {
      for (auto& l : langs) apply(l.second.get(), events.back());
    } catch (...) {
      events.pop_back();  // a declaration that cannot be made is not replayed into later languages either
      throw;
    }
  }
};

Lang::Lang(Impl* i) : impl(i) { live_langs().insert(this); }
Lang::~Lang() { live_langs().erase(this); }

Handle::Handle(Lang* l, Impl* i) : lang(l), impl(i) {
  next = i->handles;
  if (next) next->prev = this;
  i->handles = this;
}
Handle::~Handle() {
  if (!impl) return;
  if (prev) prev->next = next;
  else impl->handles = next;
  if (next) next->prev = prev;
}

LangRegistrar::LangRegistrar(const char* name, const char* alias1, const char* alias2, LangFactory factory) {
  registry().push_back(Registered{name, factory});
  aliases().push_back(std::make_pair(std::string(name), std::string(name)));
  if (alias1) aliases().push_back(std::make_pair(std::string(alias1), std::string(name)));
  if (alias2) aliases().push_back(std::make_pair(std::string(alias2), std::string(name)));
}

Impl* impl_of(Lang* l) { return l->impl; }

bool valid_global_name(const std::string& name) {
  if (name.empty() || !ident_char(name[0], true) || std::isupper(static_cast<unsigned char>(name[0]))) return false;
  for (std::size_t k = 1; k < name.size(); ++k)
    if (!ident_char(name[k], false)) return false;
  return true;
}

static void check_global_name(const std::string& name) {
  if (!valid_global_name(name))
    throw Error("nfcpoly: '" + name + "' is not a usable global name (a lower-case identifier)");
}

Lang* get_lang(Impl* impl, std::string_view language) {
  std::string canonical;
  for (auto& a : aliases())
    if (language == a.first) canonical = a.second;
  if (canonical.empty()) {
    std::string have;
    std::vector<std::string> names = nfcpoly::Context::languages();
    for (std::size_t k = 0; k < names.size(); ++k) have += (k ? ", " : "") + names[k];
    throw UnsupportedLanguage("nfcpoly: unsupported language '" + std::string(language) + "' (available: " + have + ")");
  }
  for (auto& l : impl->langs)
    if (l.first == canonical) return l.second.get();
  LangFactory factory = nullptr;
  for (auto& r : registry())
    if (r.name == canonical) factory = r.factory;
  std::unique_ptr<Lang> l = factory(impl);
  for (const Event& e : impl->events) apply(l.get(), e);
  Lang* raw = l.get();
  impl->langs.push_back(std::make_pair(canonical, std::move(l)));
  return raw;
}

[[noreturn]] void raise_script_error(Lang* l, const std::string& cls, const std::string& msg,
                                     std::vector<std::string> backtrace, bool syntax) {
  l->exc_serial = ++g_serial;
  if (syntax) throw SyntaxError(cls + ": " + msg);
  throw ScriptError(cls, msg, std::move(backtrace), l, l->exc_serial);
}

// ---- declarations -------------------------------------------------------------------------------------------------
ClassInfo* find_class(Impl* impl, const void* key) {
  auto it = impl->classes.find(key);
  return it == impl->classes.end() ? nullptr : it->second;
}

std::string class_name_hint(const void* key) {
  auto it = hints().find(key);
  return it == hints().end() ? std::string("a registered class") : it->second;
}

void declare_fn(Impl* impl, const std::string& name, std::unique_ptr<Callable> c) {
  check_global_name(name);
  Event e;
  e.kind = Event::Fn;
  e.name = name;
  e.c = c.get();
  impl->callables.push_back(std::move(c));
  impl->record(std::move(e));
}

void declare_value(Impl* impl, const std::string& name, const Var& v) {
  check_global_name(name);
  Event e;
  e.kind = Event::Val;
  e.name = name;
  e.v = deep(v);  // arrays are copied into plain data, visible in every language
  if (e.v.kind() == Var::Script) {
    // Not plain data (a function, a table with keys, ...): only its own language can hold it.
    Lang* l = source_lang(e.v);
    if (!l) empty_value();
    if (l->impl != impl) throw Error("nfcpoly: a script value of another Context cannot be declared here");
    e.only = l->name();
  }
  impl->record(std::move(e));
}

void declare_variable(Impl* impl, const std::string& name, std::unique_ptr<Callable> get, std::unique_ptr<Callable> set) {
  check_global_name(name);
  Event e;
  e.kind = Event::Variable;
  e.name = name;
  e.c = get.get();
  e.c2 = set.get();
  impl->callables.push_back(std::move(get));
  if (set) impl->callables.push_back(std::move(set));
  impl->record(std::move(e));
}

ClassInfo* declare_class(Impl* impl, const void* key, const std::string& name) {
  if (name.empty() || !std::isupper(static_cast<unsigned char>(name[0])))
    throw Error("nfcpoly: '" + name + "' is not a script class name (a constant: upper-case first letter)");
  for (std::size_t k = 1; k < name.size(); ++k)
    if (!ident_char(name[k], false)) throw Error("nfcpoly: '" + name + "' is not a script class name");
  if (impl->classes.count(key)) throw Error("nfcpoly: this C++ class is already registered as " + impl->classes[key]->name);
  for (auto& kv : impl->classes)
    if (kv.second->name == name) throw Error("nfcpoly: the script class name " + name + " is already registered");
  ClassInfo* ci = new ClassInfo;
  ci->name = name;
  ci->key = key;
  impl->classes[key] = ci;
  hints()[key] = name;
  Event e;
  e.kind = Event::Class;
  e.ci = ci;
  impl->record(std::move(e));
  return ci;
}

void declare_method(Impl* impl, ClassInfo* ci, const std::string& name, std::unique_ptr<Callable> c) {
  if (name.empty()) throw Error("nfcpoly: empty method name");
  Event e;
  e.kind = Event::Method;
  e.ci = ci;
  e.name = name;
  e.c = c.get();
  ci->methods.push_back(std::make_pair(name, c.get()));
  impl->callables.push_back(std::move(c));
  impl->record(std::move(e));
}

void declare_prop(Impl* impl, ClassInfo* ci, const std::string& name, std::unique_ptr<Callable> get,
                  std::unique_ptr<Callable> set) {
  if (name.empty()) throw Error("nfcpoly: empty field name");
  Event e;
  e.kind = Event::Prop;
  e.ci = ci;
  e.name = name;
  e.c = get.get();
  e.c2 = set.get();
  ClassInfo::Prop p;
  p.name = name;
  p.get = get.get();
  p.set = set.get();
  ci->props.push_back(p);
  impl->callables.push_back(std::move(get));
  if (set) impl->callables.push_back(std::move(set));
  impl->record(std::move(e));
}

void declare_ctor(Impl* impl, ClassInfo* ci, std::unique_ptr<Callable> c) {
  Event e;
  e.kind = Event::Ctor;
  e.ci = ci;
  e.c = c.get();
  ci->ctor = c.get();
  impl->callables.push_back(std::move(c));
  impl->record(std::move(e));
}

// ---- evaluation and script values ----------------------------------------------------------------------------------
Var eval_in(Impl* impl, std::string_view language, std::string_view code) {
  Lang* l = get_lang(impl, language);
  return l->eval(code);
}

Var call_in(const Var& target, const std::string& method, const std::vector<Var>& args) {
  Lang* l = source_lang(target);
  if (!l) empty_value();
  return l->call(target, method, args);
}

Impl* impl_for(const Var& v) {
  Lang* l = source_lang(v);
  if (!l) empty_value();
  return l->impl;
}

Var deep(const Var& v) {
  if (v.kind() != Var::Script) return v;
  Lang* l = source_lang(v);
  return l ? l->to_var(v) : v;
}

std::string inspect_of(const Var& v) {
  Lang* l = source_lang(v);
  if (!l) return v.kind() == Var::Str ? v.s() : std::string(v.kind_name());
  return l->inspect(v);
}

std::string type_name_of(const Var& v) {
  if (v.kind() == Var::Obj) return v.ci()->name;
  Lang* l = source_lang(v);
  return l ? l->type_name(v) : std::string(v.kind_name());
}

bool is_array_value(const Var& v) {
  if (v.kind() != Var::Script) return false;
  Lang* l = source_lang(v);
  return l && l->is_array(v);
}

bool is_map_value(const Var& v) {
  if (v.kind() != Var::Script) return false;
  Lang* l = source_lang(v);
  return l && l->is_map(v);
}

const char* Var::kind_name() const {
  switch (k_) {
    case Nil: return "nil";
    case Bool: return "boolean";
    case Int: return "integer";
    case Float: return "float";
    case Str: return "string";
    case Arr: return "array";
    case Obj: return "object";
    case Script: return "script value";
    case Map: return "map";
  }
  return "?";
}

static std::string got_name(const Var& v) {
  if (v.kind() == Var::Obj) return v.ci()->name;
  if (v.kind() == Var::Script) return type_name_of(v);
  return v.kind_name();
}

void conversion_error(const Var& v, const char* want) {
  throw ConversionError(std::string("expected ") + want + ", got " + got_name(v));
}
void range_error(const char* what) { throw ConversionError(what); }
void unregistered_class(const void* key) {
  throw ConversionError("nfcpoly: a C++ object of a class that is not registered (" + class_name_hint(key) +
                        ") crossed into the script without Context::def_class");
}
void empty_value() { throw Error("nfcpoly: the Value is empty or its context is gone"); }

}  // namespace detail

// ---- Context ------------------------------------------------------------------------------------------------------
Context::Context() : p_(new detail::Impl) {}
Context::~Context() {}

std::vector<std::string> Context::languages() {
  std::vector<std::string> names;
  for (auto& r : detail::registry()) names.push_back(r.name);
  std::sort(names.begin(), names.end());
  return names;
}

// ---- JSON ------------------------------------------------------------------------------------------------------------
namespace detail {

// A node is 16 bytes. A container's `end` is the index just past its subtree (so a sibling is one jump away) and `n` its
// element count (pairs for an object: key node, value subtree, key node, ...). A string is `off`/`len` in `bytes`.
struct JNode {
  std::uint8_t t;
  std::uint32_t end;
  union {
    long long i;
    double d;
    struct {
      std::uint32_t off, len;
    } s;
    std::uint64_t n;
  } u;
};

struct JsonDoc {
  long refs = 1;
  std::vector<JNode> nodes;
  std::string bytes;
  static Json make(JsonDoc* d, std::uint32_t n) { return Json(d, n); }
};

void json_ref(JsonDoc* d) { ++d->refs; }
void json_unref(JsonDoc* d) {
  if (--d->refs == 0) delete d;
}

namespace {

constexpr int kJsonMaxDepth = 1000;

struct JsonParser {
  std::string_view in;
  std::size_t p = 0;
  JsonDoc* doc;
  std::unordered_map<std::string, std::uint32_t> keys;  // object keys, stored once in doc->bytes
  std::string tmp;

  [[noreturn]] void fail(const std::string& what, std::size_t at) {
    std::size_t line = 1, col = 1;
    for (std::size_t k = 0; k < at && k < in.size(); ++k) {
      if (in[k] == '\n') {
        ++line;
        col = 1;
      } else {
        ++col;
      }
    }
    throw JsonError("JSON: " + what + " at line " + std::to_string(line) + ", column " + std::to_string(col));
  }
  [[noreturn]] void unexpected() {
    if (p >= in.size()) fail("unexpected end of input", p);
    unsigned char c = static_cast<unsigned char>(in[p]);
    std::string shown = c >= 0x20 && c < 0x7f ? std::string("'") + static_cast<char>(c) + "'" : "byte " + std::to_string(c);
    fail("unexpected " + shown, p);
  }
  void ws() {
    while (p < in.size() && (in[p] == ' ' || in[p] == '\t' || in[p] == '\n' || in[p] == '\r')) ++p;
  }
  std::uint32_t push(std::uint8_t t) {
    if (doc->nodes.size() >= 0xffffffffu) fail("document too large", p);
    JNode n;
    n.t = t;
    n.end = static_cast<std::uint32_t>(doc->nodes.size() + 1);
    n.u.n = 0;
    doc->nodes.push_back(n);
    return static_cast<std::uint32_t>(doc->nodes.size() - 1);
  }
  static void put_utf8(std::string& out, unsigned cp) {
    if (cp < 0x80) {
      out += static_cast<char>(cp);
    } else if (cp < 0x800) {
      out += static_cast<char>(0xc0 | (cp >> 6));
      out += static_cast<char>(0x80 | (cp & 0x3f));
    } else if (cp < 0x10000) {
      out += static_cast<char>(0xe0 | (cp >> 12));
      out += static_cast<char>(0x80 | ((cp >> 6) & 0x3f));
      out += static_cast<char>(0x80 | (cp & 0x3f));
    } else {
      out += static_cast<char>(0xf0 | (cp >> 18));
      out += static_cast<char>(0x80 | ((cp >> 12) & 0x3f));
      out += static_cast<char>(0x80 | ((cp >> 6) & 0x3f));
      out += static_cast<char>(0x80 | (cp & 0x3f));
    }
  }
  int hex4(std::size_t at) {
    if (at + 4 > in.size()) fail("unexpected end of input in a \\u escape", in.size());
    int v = 0;
    for (std::size_t k = at; k < at + 4; ++k) {
      char c = in[k];
      int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
      if (d < 0) fail("bad \\u escape", k);
      v = v * 16 + d;
    }
    return v;
  }
  // The length of the UTF-8 sequence at q (1..4), or 0 when it is not valid UTF-8.
  static int utf8_len(std::string_view s, std::size_t q) {
    unsigned char c = static_cast<unsigned char>(s[q]);
    int n;
    unsigned cp;
    if (c < 0x80) return 1;
    if (c >= 0xc2 && c <= 0xdf) n = 2, cp = c & 0x1f;
    else if (c >= 0xe0 && c <= 0xef) n = 3, cp = c & 0x0f;
    else if (c >= 0xf0 && c <= 0xf4) n = 4, cp = c & 0x07;
    else return 0;
    if (q + n > s.size()) return 0;
    for (int k = 1; k < n; ++k) {
      unsigned char cc = static_cast<unsigned char>(s[q + k]);
      if ((cc & 0xc0) != 0x80) return 0;
      cp = (cp << 6) | (cc & 0x3f);
    }
    if ((n == 3 && (cp < 0x800 || (cp >= 0xd800 && cp <= 0xdfff))) || (n == 4 && (cp < 0x10000 || cp > 0x10ffff))) return 0;
    return n;
  }
  // The string at p (on the '"'), decoded into tmp.
  void string_body() {
    std::size_t start = p++;
    tmp.clear();
    for (;;) {
      std::size_t run = p;  // copy plain runs in one go
      while (p < in.size() && in[p] != '"' && in[p] != '\\' && static_cast<unsigned char>(in[p]) >= 0x20 &&
             static_cast<unsigned char>(in[p]) < 0x80)
        ++p;
      tmp.append(in.data() + run, p - run);
      if (p >= in.size()) fail("unterminated string", start);
      unsigned char c = static_cast<unsigned char>(in[p]);
      if (c == '"') {
        ++p;
        return;
      }
      if (c < 0x20) fail("control character in a string", p);
      if (c >= 0x80) {
        int n = utf8_len(in, p);
        if (!n) fail("invalid UTF-8 in a string", p);
        tmp.append(in.data() + p, static_cast<std::size_t>(n));
        p += static_cast<std::size_t>(n);
        continue;
      }
      // a backslash
      if (p + 1 >= in.size()) fail("unterminated string", start);
      char e = in[p + 1];
      p += 2;
      switch (e) {
        case '"': tmp += '"'; break;
        case '\\': tmp += '\\'; break;
        case '/': tmp += '/'; break;
        case 'b': tmp += '\b'; break;
        case 'f': tmp += '\f'; break;
        case 'n': tmp += '\n'; break;
        case 'r': tmp += '\r'; break;
        case 't': tmp += '\t'; break;
        case 'u': {
          unsigned cp = static_cast<unsigned>(hex4(p));
          p += 4;
          if (cp >= 0xd800 && cp <= 0xdbff && p + 6 <= in.size() && in[p] == '\\' && in[p + 1] == 'u') {
            unsigned lo = static_cast<unsigned>(hex4(p + 2));
            if (lo >= 0xdc00 && lo <= 0xdfff) {
              cp = 0x10000 + ((cp - 0xd800) << 10) + (lo - 0xdc00);
              p += 6;
            }
          }
          if (cp >= 0xd800 && cp <= 0xdfff) cp = 0xfffd;  // a lone surrogate
          put_utf8(tmp, cp);
          break;
        }
        default: fail(std::string("bad escape '\\") + e + "'", p - 2);
      }
    }
  }
  void string_node(bool key) {
    string_body();
    std::uint32_t n = push(Json::Str);
    std::uint32_t off;
    if (key) {
      auto it = keys.find(tmp);
      if (it != keys.end()) {
        off = it->second;
      } else {
        off = static_cast<std::uint32_t>(doc->bytes.size());
        doc->bytes += tmp;
        keys.emplace(tmp, off);
      }
    } else {
      off = static_cast<std::uint32_t>(doc->bytes.size());
      doc->bytes += tmp;
    }
    if (doc->bytes.size() > 0xffffffffu) fail("document too large", p);
    doc->nodes[n].u.s.off = off;
    doc->nodes[n].u.s.len = static_cast<std::uint32_t>(tmp.size());
  }
  void number() {
    std::size_t start = p;
    bool real = false;
    if (in[p] == '-') ++p;
    if (p >= in.size() || !std::isdigit(static_cast<unsigned char>(in[p]))) fail("bad number", start);
    if (in[p] == '0') {
      ++p;
    } else {
      while (p < in.size() && std::isdigit(static_cast<unsigned char>(in[p]))) ++p;
    }
    if (p < in.size() && in[p] == '.') {
      real = true;
      ++p;
      if (p >= in.size() || !std::isdigit(static_cast<unsigned char>(in[p]))) fail("bad number", start);
      while (p < in.size() && std::isdigit(static_cast<unsigned char>(in[p]))) ++p;
    }
    if (p < in.size() && (in[p] == 'e' || in[p] == 'E')) {
      real = true;
      ++p;
      if (p < in.size() && (in[p] == '+' || in[p] == '-')) ++p;
      if (p >= in.size() || !std::isdigit(static_cast<unsigned char>(in[p]))) fail("bad number", start);
      while (p < in.size() && std::isdigit(static_cast<unsigned char>(in[p]))) ++p;
    }
    std::string text(in.data() + start, p - start);
    if (!real) {
      errno = 0;
      char* e = nullptr;
      long long v = std::strtoll(text.c_str(), &e, 10);
      if (errno == 0) {
        std::uint32_t n = push(Json::Int);
        doc->nodes[n].u.i = v;
        return;
      }
    }
    std::uint32_t n = push(Json::Num);
    doc->nodes[n].u.d = std::strtod(text.c_str(), nullptr);
  }
  void literal(const char* word, std::uint8_t t) {
    std::size_t len = std::strlen(word);
    if (in.substr(p, len) != word) unexpected();
    p += len;
    push(t);
  }
  void value(int depth) {
    ws();
    if (p >= in.size()) unexpected();
    char c = in[p];
    if (c == '{' || c == '[') {
      if (depth >= kJsonMaxDepth) fail("nested too deeply", p);
      bool obj = c == '{';
      std::uint32_t self = push(obj ? Json::Obj : Json::Arr);
      ++p;
      std::uint64_t count = 0;
      ws();
      if (p < in.size() && in[p] == (obj ? '}' : ']')) {
        ++p;
      } else {
        for (;;) {
          if (obj) {
            ws();
            if (p >= in.size() || in[p] != '"') unexpected();
            string_node(true);
            ws();
            if (p >= in.size() || in[p] != ':') unexpected();
            ++p;
          }
          value(depth + 1);
          ++count;
          ws();
          if (p < in.size() && in[p] == ',') {
            ++p;
            continue;
          }
          if (p < in.size() && in[p] == (obj ? '}' : ']')) {
            ++p;
            break;
          }
          unexpected();
        }
      }
      doc->nodes[self].u.n = count;
      doc->nodes[self].end = static_cast<std::uint32_t>(doc->nodes.size());
    } else if (c == '"') {
      string_node(false);
    } else if (c == '-' || (c >= '0' && c <= '9')) {
      number();
    } else if (c == 't') {
      literal("true", Json::True);
    } else if (c == 'f') {
      literal("false", Json::False);
    } else if (c == 'n') {
      literal("null", Json::Null);
    } else {
      unexpected();
    }
  }
};

void json_quote(std::string& out, std::string_view s) {
  static const char hex[] = "0123456789abcdef";
  out += '"';
  std::size_t run = 0;
  for (std::size_t k = 0; k < s.size(); ++k) {
    unsigned char c = static_cast<unsigned char>(s[k]);
    if (c >= 0x20 && c != '"' && c != '\\') continue;
    out.append(s.data() + run, k - run);
    run = k + 1;
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      default:
        out += "\\u00";
        out += hex[c >> 4];
        out += hex[c & 15];
    }
  }
  out.append(s.data() + run, s.size() - run);
  out += '"';
}

void json_number(std::string& out, double d) {
  if (!std::isfinite(d)) throw JsonError("JSON: " + std::string(std::isnan(d) ? "NaN" : "an infinity") + " cannot be encoded");
  char buf[32];
  std::snprintf(buf, sizeof buf, "%.17g", d);
  // the shortest of %.15g..%.17g that reads back the same
  for (int prec = 15; prec < 17; ++prec) {
    char b2[32];
    std::snprintf(b2, sizeof b2, "%.*g", prec, d);
    if (std::strtod(b2, nullptr) == d) {
      std::memcpy(buf, b2, sizeof b2);
      break;
    }
  }
  out += buf;
  if (!std::strpbrk(buf, ".eEn")) out += ".0";  // stays a float when read back
}

std::uint32_t json_skip(const JsonDoc* d, std::uint32_t n) {
  const JNode& x = d->nodes[n];
  return x.t == Json::Arr || x.t == Json::Obj ? x.end : n + 1;
}

void json_encode_node(std::string& out, const JsonDoc* d, std::uint32_t n) {
  const JNode& x = d->nodes[n];
  switch (x.t) {
    case Json::Null: out += "null"; break;
    case Json::False: out += "false"; break;
    case Json::True: out += "true"; break;
    case Json::Int: out += std::to_string(x.u.i); break;
    case Json::Num: json_number(out, x.u.d); break;
    case Json::Str: json_quote(out, std::string_view(d->bytes.data() + x.u.s.off, x.u.s.len)); break;
    case Json::Arr:
    case Json::Obj: {
      bool obj = x.t == Json::Obj;
      out += obj ? '{' : '[';
      std::uint32_t c = n + 1;
      for (std::uint64_t k = 0; k < x.u.n; ++k) {
        if (k) out += ',';
        if (obj) {
          json_encode_node(out, d, c++);
          out += ':';
        }
        json_encode_node(out, d, c);
        c = json_skip(d, c);
      }
      out += obj ? '}' : ']';
      break;
    }
  }
}

Var json_var(const JsonDoc* d, std::uint32_t n) {
  const JNode& x = d->nodes[n];
  switch (x.t) {
    case Json::Null: return Var();
    case Json::False: return Var::boolean(false);
    case Json::True: return Var::boolean(true);
    case Json::Int: return Var::integer(x.u.i);
    case Json::Num: return Var::real(x.u.d);
    case Json::Str: return Var::string(std::string(d->bytes.data() + x.u.s.off, x.u.s.len));
    case Json::Arr: {
      std::vector<Var> out;
      out.reserve(static_cast<std::size_t>(x.u.n));
      for (std::uint32_t c = n + 1; c < x.end; c = json_skip(d, c)) out.push_back(json_var(d, c));
      return Var::array(std::move(out));
    }
    case Json::Obj: {
      std::vector<std::string> keys;
      std::vector<Var> vals;
      keys.reserve(static_cast<std::size_t>(x.u.n));
      vals.reserve(static_cast<std::size_t>(x.u.n));
      for (std::uint32_t c = n + 1; c < x.end;) {
        const JNode& k = d->nodes[c];
        keys.emplace_back(d->bytes.data() + k.u.s.off, k.u.s.len);
        vals.push_back(json_var(d, c + 1));
        c = json_skip(d, c + 1);
      }
      return Var::map(std::move(keys), std::move(vals));
    }
  }
  return Var();
}

void json_encode_var(std::string& out, const Var& v0, int depth) {
  if (depth > kJsonMaxDepth) throw JsonError("JSON: value nested too deeply (or cyclic)");
  Var v = deep(v0);
  switch (v.kind()) {
    case Var::Nil: out += "null"; return;
    case Var::Bool: out += v.b() ? "true" : "false"; return;
    case Var::Int: out += std::to_string(v.i()); return;
    case Var::Float: json_number(out, v.d()); return;
    case Var::Str: json_quote(out, v.s()); return;
    case Var::Arr:
      out += '[';
      for (std::size_t k = 0; k < v.a().size(); ++k) {
        if (k) out += ',';
        json_encode_var(out, v.a()[k], depth + 1);
      }
      out += ']';
      return;
    case Var::Map:
      out += '{';
      for (std::size_t k = 0; k < v.a().size(); ++k) {
        if (k) out += ',';
        json_quote(out, v.keys()[k]);
        out += ':';
        json_encode_var(out, v.a()[k], depth + 1);
      }
      out += '}';
      return;
    case Var::Obj:
      if (v.ci()->key == type_key<Json>()) {
        out += static_cast<const Json*>(v.ptr())->encode();
        return;
      }
      throw JsonError("JSON: a " + v.ci()->name + " object cannot be encoded");
    case Var::Script: throw JsonError("JSON: a " + type_name_of(v) + " cannot be encoded");
  }
}

}  // namespace
}  // namespace detail

Json::Json(detail::JsonDoc* d, std::uint32_t n) : doc_(d), node_(n) { detail::json_ref(d); }

Json Json::parse(std::string_view text) {
  detail::JsonDoc* d = new detail::JsonDoc;
  try {
    detail::JsonParser ps{text, 0, d, {}, {}};
    d->nodes.reserve(text.size() / 8 + 1);
    ps.value(0);
    ps.ws();
    if (ps.p != text.size()) ps.unexpected();
    d->nodes.shrink_to_fit();
    d->bytes.shrink_to_fit();
  } catch (...) {
    delete d;
    throw;
  }
  Json j(d, 0);
  detail::json_unref(d);  // j holds the only reference
  return j;
}

Json::Type Json::type() const { return doc_ ? static_cast<Type>(doc_->nodes[node_].t) : Null; }

const char* Json::type_name() const {
  switch (type()) {
    case Null: return "null";
    case False:
    case True: return "boolean";
    case Int: return "integer";
    case Num: return "number";
    case Str: return "string";
    case Arr: return "array";
    case Obj: return "object";
  }
  return "?";
}

std::size_t Json::size() const { return is_container() ? static_cast<std::size_t>(doc_->nodes[node_].u.n) : 0; }

static JsonError json_type_error(const Json& j, const char* want) {
  return JsonError(std::string("JSON: expected ") + want + ", got " + j.type_name());
}

Json Json::at(std::size_t i) const {
  if (type() != Arr) throw json_type_error(*this, "an array");
  if (i >= size()) throw JsonError("JSON: index " + std::to_string(i) + " out of range (size " + std::to_string(size()) + ")");
  std::uint32_t c = node_ + 1;
  for (std::size_t k = 0; k < i; ++k) c = detail::json_skip(doc_, c);
  return Json(doc_, c);
}

std::optional<Json> Json::find(std::string_view key) const {
  if (type() != Obj) throw json_type_error(*this, "an object");
  const detail::JNode& x = doc_->nodes[node_];
  std::uint32_t hit = 0;
  for (std::uint32_t c = node_ + 1; c < x.end;) {
    const detail::JNode& k = doc_->nodes[c];
    if (k.u.s.len == key.size() && std::memcmp(doc_->bytes.data() + k.u.s.off, key.data(), key.size()) == 0) hit = c + 1;
    c = detail::json_skip(doc_, c + 1);
  }
  if (!hit) return std::nullopt;
  return Json(doc_, hit);
}

Json Json::get(std::string_view key) const {
  std::optional<Json> j = find(key);
  if (!j) throw JsonError("JSON: no member '" + std::string(key) + "'");
  return *j;
}

std::string Json::key(std::size_t i) const {
  if (type() != Obj) throw json_type_error(*this, "an object");
  if (i >= size()) throw JsonError("JSON: index " + std::to_string(i) + " out of range (size " + std::to_string(size()) + ")");
  std::uint32_t c = node_ + 1;
  for (std::size_t k = 0; k < i; ++k) c = detail::json_skip(doc_, c + 1);
  const detail::JNode& n = doc_->nodes[c];
  return std::string(doc_->bytes.data() + n.u.s.off, n.u.s.len);
}

std::vector<std::string> Json::keys() const {
  if (type() != Obj) throw json_type_error(*this, "an object");
  std::vector<std::string> out;
  const detail::JNode& x = doc_->nodes[node_];
  for (std::uint32_t c = node_ + 1; c < x.end; c = detail::json_skip(doc_, c + 1))
    out.emplace_back(doc_->bytes.data() + doc_->nodes[c].u.s.off, doc_->nodes[c].u.s.len);
  return out;
}

Json Json::pointer(std::string_view ptr) const {
  Json cur = *this;
  if (ptr.empty()) return cur;
  if (ptr[0] != '/') throw JsonError("JSON: a JSON pointer starts with '/': " + std::string(ptr));
  std::size_t p = 1;
  for (;;) {
    std::size_t e = ptr.find('/', p);
    std::string_view raw = ptr.substr(p, e == std::string_view::npos ? std::string_view::npos : e - p);
    std::string tok;
    for (std::size_t k = 0; k < raw.size(); ++k) {
      if (raw[k] == '~' && k + 1 < raw.size() && (raw[k + 1] == '0' || raw[k + 1] == '1')) {
        tok += raw[k + 1] == '0' ? '~' : '/';
        ++k;
      } else {
        tok += raw[k];
      }
    }
    if (cur.type() == Arr) {
      bool digits = !tok.empty() && (tok == "0" || tok[0] != '0');
      for (char c : tok) digits = digits && c >= '0' && c <= '9';
      if (!digits || tok.size() > 18) throw JsonError("JSON: '" + tok + "' is not an array index (pointer " + std::string(ptr) + ")");
      cur = cur.at(static_cast<std::size_t>(std::stoll(tok)));
    } else if (cur.type() == Obj) {
      std::optional<Json> m = cur.find(tok);
      if (!m) throw JsonError("JSON: no member '" + tok + "' (pointer " + std::string(ptr) + ")");
      cur = *m;
    } else {
      throw JsonError("JSON: pointer " + std::string(ptr) + " goes into a " + cur.type_name());
    }
    if (e == std::string_view::npos) return cur;
    p = e + 1;
  }
}

bool Json::boolean() const {
  if (type() == True) return true;
  if (type() == False) return false;
  throw json_type_error(*this, "a boolean");
}

long long Json::integer() const {
  if (type() == Int) return doc_->nodes[node_].u.i;
  if (type() == Num) {
    double d = doc_->nodes[node_].u.d;
    if (d >= -9.2e18 && d <= 9.2e18 && d == static_cast<double>(static_cast<long long>(d))) return static_cast<long long>(d);
    throw JsonError("JSON: the number is not an integer");
  }
  throw json_type_error(*this, "an integer");
}

double Json::number() const {
  if (type() == Int) return static_cast<double>(doc_->nodes[node_].u.i);
  if (type() == Num) return doc_->nodes[node_].u.d;
  throw json_type_error(*this, "a number");
}

std::string_view Json::string() const {
  if (type() != Str) throw json_type_error(*this, "a string");
  const detail::JNode& n = doc_->nodes[node_];
  return std::string_view(doc_->bytes.data() + n.u.s.off, n.u.s.len);
}

std::string Json::encode() const {
  if (!doc_) return "null";
  std::string out;
  detail::json_encode_node(out, doc_, node_);
  return out;
}

Value Json::value() const { return doc_ ? Value(detail::json_var(doc_, node_)) : Value(); }

std::size_t Json::memory() const {
  return doc_ ? sizeof(detail::JsonDoc) + doc_->nodes.capacity() * sizeof(detail::JNode) + doc_->bytes.capacity() : 0;
}

std::string json_encode(const Value& value) {
  std::string out;
  detail::json_encode_var(out, value.var(), 0);
  return out;
}

Value json_decode(std::string_view text) { return Json::parse(text).value(); }

namespace detail {
// The object bound as `json` (Context::enable_json).
struct JsonModule {};
}  // namespace detail

Context& Context::enable_json() {
  detail::Impl* im = impl();
  if (detail::find_class(im, detail::type_key<Json>())) return *this;  // already enabled
  // A member as a script value: scalars as plain values, arrays and objects as Json nodes of the same document.
  auto node = [im](const Json& j) -> Value {
    if (j.is_container()) return Value(detail::wrap_new<Json>(im, new Json(j)));
    return j.value();
  };
  def_class<Json>("Json")
      .method_fn("get", [node](const Json& j, Value k) -> Value {  // a key, or a 0-based index; nil when missing
        if (k.is_string()) {
          std::optional<Json> m = j.find(k.as<std::string>());
          return m ? node(*m) : Value();
        }
        long long i = k.as<long long>();
        if (j.type() != Json::Arr) throw JsonError(std::string("JSON: expected an array, got ") + j.type_name());
        if (i < 0 || static_cast<std::size_t>(i) >= j.size()) return Value();
        return node(j.at(static_cast<std::size_t>(i)));
      })
      .method_fn("has", [](const Json& j, std::string k) { return j.type() == Json::Obj && j.find(k).has_value(); })
      .method_fn("pointer", [node](const Json& j, std::string p) { return node(j.pointer(p)); })
      .method_fn("size", [](const Json& j) { return static_cast<long long>(j.size()); })
      .method_fn("keys", [](const Json& j) { return j.keys(); })
      .method_fn("type", [](const Json& j) { return std::string(j.type_name()); })
      .method_fn("value", [](const Json& j) { return j.value(); })
      .method_fn("encode", [](const Json& j) { return j.encode(); })
      .method_fn("memory", [](const Json& j) { return static_cast<long long>(j.memory()); });
  def_class<detail::JsonModule>("JsonModule")
      .method_fn("decode", [](detail::JsonModule&, std::string s) { return json_decode(s); })
      .method_fn("parse", [](detail::JsonModule&, std::string s) { return Json::parse(s); })
      .method_fn("encode", [](detail::JsonModule&, Value v) { return json_encode(v); });
  detail::find_class(im, detail::type_key<detail::JsonModule>())->module = true;
  static detail::JsonModule the_module;  // stateless: one object serves every context
  bind("json", the_module);
  return *this;
}

// ---- ffi -------------------------------------------------------------------------------------------------------------
namespace detail {

struct FfiState {
  nfcffi::cdef::Decls decls;
  nfcffi::cdef::Lib process;  // RTLD_DEFAULT
};
struct FfiModule {
  std::shared_ptr<FfiState> st;
};
struct FfiLibrary {
  std::shared_ptr<FfiState> st;
  std::shared_ptr<nfcffi::cdef::Lib> lib;
};

namespace {

template <class F>
auto ffi_guard(F f) -> decltype(f()) {
  try {
    return f();
  } catch (const nfcffi::cdef::Error& e) {
    throw FfiError(e.what());
  }
}

Value ffi_call(FfiState& st, const nfcffi::cdef::Lib& lib, const std::string& name, const std::vector<Value>& args) {
  return ffi_guard([&] {
    const nfcffi::cdef::Proto* p = st.decls.find(name);
    if (!p) throw FfiError("ffi: '" + name + "' is not declared (ffi.cdef)");
    void* fn = lib.sym(name);
    if (args.size() < p->params.size() || (!p->variadic && args.size() > p->params.size()))
      throw FfiError("ffi: " + name + " takes " + std::to_string(p->params.size()) + (p->variadic ? " or more" : "") +
                     " arguments, got " + std::to_string(args.size()));
    nfcffi::cdef::Call call(*p);
    std::vector<std::string> strings;  // C strings for the call
    strings.reserve(args.size());
    for (std::size_t k = 0; k < args.size(); ++k) {
      const Var& v = args[k].var();
      const nfcffi::cdef::Type* t = call.next_type();
      bool ptr = t && t->is_pointer();
      auto bad = [&](const char* what) {
        return FfiError("ffi: argument " + std::to_string(k + 1) + " of " + name + ": " + what + ", got " +
                        (v.kind() == Var::Obj ? v.ci()->name : std::string(v.kind_name())));
      };
      switch (v.kind()) {
        case Var::Nil:
          if (t && !ptr) throw bad("expected a number");
          call.pointer(nullptr);
          break;
        case Var::Bool:
          if (ptr) throw bad("expected a pointer");
          call.integer(v.b() ? 1 : 0);
          break;
        case Var::Int:
          if (ptr) call.pointer(reinterpret_cast<const void*>(static_cast<std::intptr_t>(v.i())));
          else call.integer(v.i());
          break;
        case Var::Float:
          if (ptr) throw bad("expected a pointer");
          if (t && !t->is_float()) {
            if (v.d() != static_cast<double>(static_cast<long long>(v.d()))) throw bad("expected an integer");
            call.integer(static_cast<long long>(v.d()));
          } else {
            call.number(v.d());
          }
          break;
        case Var::Str:
          if (t && !ptr) throw bad("expected a number");
          strings.push_back(v.s());
          call.pointer(strings.back().c_str());
          break;
        case Var::Obj:
          if (v.ci()->key == type_key<FfiBuffer>() && (!t || ptr)) {
            call.pointer(static_cast<FfiBuffer*>(v.ptr())->bytes.data());
            break;
          }
          throw bad(ptr ? "expected a pointer" : "expected a number");
        default: throw bad(ptr ? "expected a pointer" : "expected a number");
      }
    }
    nfcffi::cdef::Result r = call.invoke(fn);
    switch (p->ret.kind) {
      case nfcffi::cdef::Type::Void: return Value();
      case nfcffi::cdef::Type::Bool: return Value(Var::boolean(r.i != 0));
      case nfcffi::cdef::Type::Float: return Value(Var::real(r.f));
      case nfcffi::cdef::Type::Double: return Value(Var::real(r.d));
      case nfcffi::cdef::Type::Str: return r.p ? Value(Var::string(static_cast<const char*>(r.p))) : Value();
      case nfcffi::cdef::Type::Ptr:
        return r.p ? Value(Var::integer(static_cast<long long>(reinterpret_cast<std::intptr_t>(r.p)))) : Value();
      default: return Value(Var::integer(r.i));  // a uint64_t past 2^63 wraps, as in Lua
    }
  });
}

}  // namespace
}  // namespace detail

Context& Context::enable_ffi() {
  detail::Impl* im = impl();
  if (detail::find_class(im, detail::type_key<detail::FfiModule>())) return *this;
  using detail::FfiLibrary;
  using detail::FfiModule;
  def_class<FfiBuffer>("FfiBuffer")
      .method_fn("size", [](const FfiBuffer& b) { return static_cast<long long>(b.bytes.size()); })
      .method_fn("address", [](FfiBuffer& b) { return static_cast<long long>(reinterpret_cast<std::intptr_t>(b.bytes.data())); })
      .method_fn("get", [](const FfiBuffer& b, long long i) {
        if (i < 0 || static_cast<std::size_t>(i) >= b.bytes.size()) throw FfiError("ffi: buffer index " + std::to_string(i) + " out of range");
        return static_cast<int>(b.bytes[static_cast<std::size_t>(i)]);
      })
      .method_fn("set", [](FfiBuffer& b, long long i, int v) {
        if (i < 0 || static_cast<std::size_t>(i) >= b.bytes.size()) throw FfiError("ffi: buffer index " + std::to_string(i) + " out of range");
        b.bytes[static_cast<std::size_t>(i)] = static_cast<unsigned char>(v);
      })
      .method_fn("string", [](const FfiBuffer& b, Value n) {  // up to the first NUL, or N bytes
        std::size_t len = 0;
        if (!n.is_nil()) {
          long long want = n.as<long long>();
          if (want < 0 || static_cast<std::size_t>(want) > b.bytes.size()) throw FfiError("ffi: length out of range");
          len = static_cast<std::size_t>(want);
        } else {
          while (len < b.bytes.size() && b.bytes[len]) ++len;
        }
        return std::string(reinterpret_cast<const char*>(b.bytes.data()), len);
      }, 0);
  def_class<FfiLibrary>("FfiLibrary")
      .method_fn("call", [](FfiLibrary& l, std::string name, std::vector<Value> args) {
        return detail::ffi_call(*l.st, *l.lib, name, args);
      })
      .method_fn("has", [](FfiLibrary& l, std::string name) { return l.st->decls.find(name) && l.lib->find(name); })
      .method_fn("name", [](FfiLibrary& l) { return l.lib->name(); });
  def_class<FfiModule>("FfiModule")
      .method_fn("cdef", [](FfiModule& m, std::string text) { detail::ffi_guard([&] { m.st->decls.cdef(text); }); })
      .method_fn("call", [](FfiModule& m, std::string name, std::vector<Value> args) {
        return detail::ffi_call(*m.st, m.st->process, name, args);
      })
      .method_fn("has", [](FfiModule& m, std::string name) { return m.st->decls.find(name) && m.st->process.find(name); })
      .method_fn("load", [](FfiModule& m, std::string name) {
        return detail::ffi_guard([&] { return FfiLibrary{m.st, std::make_shared<nfcffi::cdef::Lib>(name)}; });
      })
      .method_fn("buffer", [](FfiModule&, Value init) {  // a size (zeroed) or a string (its bytes and a NUL)
        FfiBuffer b;
        if (init.is_string()) {
          std::string s = init.as<std::string>();
          b.bytes.assign(s.begin(), s.end());
          b.bytes.push_back(0);
        } else {
          long long n = init.as<long long>();
          if (n < 0 || n > (1LL << 32)) throw FfiError("ffi: buffer size out of range");
          b.bytes.assign(static_cast<std::size_t>(n), 0);
        }
        return b;
      })
      .method_fn("string", [](FfiModule&, Value at, Value n) {  // bytes at an address or of a buffer
        const char* p = nullptr;
        if (at.var().kind() == detail::Var::Obj && at.var().ci()->key == detail::type_key<FfiBuffer>())
          p = reinterpret_cast<const char*>(static_cast<FfiBuffer*>(at.var().ptr())->bytes.data());
        else if (!at.is_nil())
          p = reinterpret_cast<const char*>(static_cast<std::intptr_t>(at.as<long long>()));
        if (!p) throw FfiError("ffi.string: a NULL pointer");
        if (n.is_nil()) return std::string(p);
        long long len = n.as<long long>();
        if (len < 0) throw FfiError("ffi.string: negative length");
        return std::string(p, static_cast<std::size_t>(len));
      }, 1);
  detail::find_class(im, detail::type_key<FfiModule>())->module = true;
  auto mod = std::make_shared<FfiModule>();
  mod->st = std::make_shared<detail::FfiState>();
  im->keep.push_back(mod);
  bind("ffi", *mod);
  return *this;
}

}  // namespace nfcpoly
