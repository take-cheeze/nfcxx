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

bool bytes_value(const Var& v, std::string& out) {
  if (v.kind() == Var::Str) {
    out = v.s();
    return true;
  }
  if (v.kind() != Var::Script) return false;
  Lang* l = source_lang(v);
  return l && l->bytes(v, out);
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

// ---- protobuf --------------------------------------------------------------------------------------------------------
namespace detail {

struct PField {
  enum Kind : std::uint8_t { Double, Float, Int32, Int64, UInt32, UInt64, SInt32, SInt64, Fixed32, Fixed64, SFixed32,
                             SFixed64, Bool, String, Bytes, Enum, Message, Map, Named };
  enum Mode : std::uint8_t { Proto2, Proto3, Editions };
  std::string name, json_name, type_name, scope;  // type_name as written, resolved from scope outwards
  int number = 0;
  Kind kind = Int32;
  Mode mode = Proto2;
  bool repeated = false, optional_kw = false, in_oneof = false, packed_set = false, packed_opt = false;
  bool packed = false, presence = false;
  int type = -1;  // Enum: index in enums; Message, Map: index in msgs (Map: the entry message)
};
struct PMessage {
  std::string name;  // full name
  std::vector<PField> fields;
  std::unordered_map<std::string, int> by_name;  // field names and JSON names
  std::unordered_map<int, int> by_number;
  bool map_entry = false;
};
struct PEnum {
  std::string name;
  std::vector<std::pair<std::string, int>> values;
};
struct ProtoPool {
  std::vector<PMessage> msgs;
  std::vector<PEnum> enums;
  std::unordered_map<std::string, int> msg_index, enum_index;
  static ProtoMessage make(const std::shared_ptr<ProtoPool>& pool, const std::shared_ptr<const std::string>& buf,
                           std::uint32_t off, std::uint32_t len, int msg) {
    ProtoMessage m;
    m.pool_ = pool;
    m.buf_ = buf;
    m.off_ = off;
    m.len_ = len;
    m.msg_ = msg;
    return m;
  }
  static const ProtoMessage* of(const Var& v) {
    if (v.kind() == Var::Obj && v.ci()->key == type_key<ProtoMessage>()) return static_cast<const ProtoMessage*>(v.ptr());
    return nullptr;
  }
  static int msg_of(const ProtoMessage& m) { return m.msg_; }
  static const std::shared_ptr<ProtoPool>& pool_sp(const ProtoMessage& m) { return m.pool_; }
  static const std::shared_ptr<const std::string>& buf_sp(const ProtoMessage& m) { return m.buf_; }
  static std::uint32_t off_of(const ProtoMessage& m) { return m.off_; }
  static const ProtoPool* pool_of(const ProtoMessage& m) { return m.pool_.get(); }
  static std::string_view bytes_of(const ProtoMessage& m) {
    return m.buf_ ? std::string_view(m.buf_->data() + m.off_, m.len_) : std::string_view();
  }
};

namespace {

constexpr int kProtoMaxDepth = 100;

bool proto_scalar_numeric(PField::Kind k) { return k != PField::String && k != PField::Bytes && k != PField::Message && k != PField::Map && k != PField::Named; }

void proto_finish(PField& f) {  // presence and packing, once the kind is known
  f.presence = !f.repeated && (f.kind == PField::Message || f.in_oneof || f.optional_kw || f.mode != PField::Proto3);
  f.packed = f.repeated && proto_scalar_numeric(f.kind) && (f.packed_set ? f.packed_opt : f.mode != PField::Proto2);
}

bool proto_resolve(ProtoPool& P, PField& f) {
  if (f.kind != PField::Named) return true;
  auto look = [&](const std::string& full) {
    auto m = P.msg_index.find(full);
    if (m != P.msg_index.end()) {
      f.kind = PField::Message;
      f.type = m->second;
      return true;
    }
    auto e = P.enum_index.find(full);
    if (e != P.enum_index.end()) {
      f.kind = PField::Enum;
      f.type = e->second;
      return true;
    }
    return false;
  };
  bool ok = false;
  if (f.type_name[0] == '.') {
    ok = look(f.type_name.substr(1));
  } else {
    std::string scope = f.scope;
    for (;;) {
      if (look(scope.empty() ? f.type_name : scope + "." + f.type_name)) {
        ok = true;
        break;
      }
      if (scope.empty()) break;
      std::size_t dot = scope.rfind('.');
      scope = dot == std::string::npos ? std::string() : scope.substr(0, dot);
    }
  }
  if (ok) proto_finish(f);
  return ok;
}

PField& proto_field(ProtoPool& P, int mi, int fi) {
  PField& f = P.msgs[static_cast<std::size_t>(mi)].fields[static_cast<std::size_t>(fi)];
  if (f.kind == PField::Named && !proto_resolve(P, f))
    throw ProtoError("protobuf: unknown type " + f.type_name + " (field " + P.msgs[static_cast<std::size_t>(mi)].name + "." + f.name + ")");
  return f;
}

int proto_msg_index(const ProtoPool& P, std::string_view type) {
  if (!type.empty() && type[0] == '.') type.remove_prefix(1);
  auto it = P.msg_index.find(std::string(type));
  if (it == P.msg_index.end()) throw ProtoError("protobuf: unknown message type " + std::string(type));
  return it->second;
}

std::string proto_json_name(const std::string& n) {  // foo_bar_baz -> fooBarBaz, as protoc
  std::string out;
  bool up = false;
  for (char c : n) {
    if (c == '_') {
      up = true;
    } else {
      out += up ? static_cast<char>(std::toupper(static_cast<unsigned char>(c))) : c;
      up = false;
    }
  }
  return out;
}

// ---- .proto text ----
struct ProtoParser {
  std::string_view in;
  ProtoPool& P;
  std::size_t p = 0;
  int line = 1;
  std::string pkg;
  PField::Mode mode = PField::Proto2;
  enum Tok { End, Ident, Num, Str, Punct };
  Tok tt = End;
  std::string tok;
  bool have = false;

  [[noreturn]] void fail(const std::string& msg) { throw ProtoError("protobuf: " + msg + " at line " + std::to_string(line)); }

  void ws() {
    for (;;) {
      while (p < in.size() && std::isspace(static_cast<unsigned char>(in[p]))) {
        if (in[p] == '\n') ++line;
        ++p;
      }
      if (p + 1 < in.size() && in[p] == '/' && in[p + 1] == '/') {
        while (p < in.size() && in[p] != '\n') ++p;
      } else if (p + 1 < in.size() && in[p] == '/' && in[p + 1] == '*') {
        std::size_t e = in.find("*/", p + 2);
        if (e == std::string_view::npos) fail("unterminated comment");
        for (std::size_t i = p; i < e; ++i)
          if (in[i] == '\n') ++line;
        p = e + 2;
      } else {
        return;
      }
    }
  }
  void lex() {
    ws();
    tok.clear();
    if (p >= in.size()) {
      tt = End;
      return;
    }
    char c = in[p];
    auto ident_char = [](char x) { return std::isalnum(static_cast<unsigned char>(x)) || x == '_' || x == '.'; };
    if (std::isalpha(static_cast<unsigned char>(c)) || c == '_' ||
        (c == '.' && p + 1 < in.size() && (std::isalpha(static_cast<unsigned char>(in[p + 1])) || in[p + 1] == '_'))) {
      while (p < in.size() && ident_char(in[p])) tok += in[p++];
      tt = Ident;
    } else if (std::isdigit(static_cast<unsigned char>(c)) || ((c == '-' || c == '+') && p + 1 < in.size() &&
                                                               (std::isdigit(static_cast<unsigned char>(in[p + 1])) || in[p + 1] == '.'))) {
      tok += in[p++];
      while (p < in.size() && (std::isalnum(static_cast<unsigned char>(in[p])) || in[p] == '.' ||
                               ((in[p] == '-' || in[p] == '+') && (tok.back() == 'e' || tok.back() == 'E'))))
        tok += in[p++];
      tt = Num;
    } else if (c == '"' || c == '\'') {
      ++p;
      while (p < in.size() && in[p] != c) {
        if (in[p] == '\n') fail("newline in a string");
        if (in[p] == '\\' && p + 1 < in.size()) ++p;
        tok += in[p++];
      }
      if (p >= in.size()) fail("unterminated string");
      ++p;
      tt = Str;
    } else {
      tok = std::string(1, c);
      ++p;
      tt = Punct;
    }
  }
  const std::string& peek() {
    if (!have) {
      lex();
      have = true;
    }
    return tok;
  }
  Tok peek_type() {
    peek();
    return tt;
  }
  std::string take() {
    peek();
    have = false;
    if (tt == End) fail("unexpected end of input");
    return tok;
  }
  void expect(const char* s) {
    std::string t = take();
    if (t != s) fail(std::string("expected '") + s + "', got '" + t + "'");
  }
  std::string ident() {
    peek();
    if (tt != Ident) fail("expected a name, got '" + tok + "'");
    return take();
  }
  std::string string_lit() {
    peek();
    if (tt != Str) fail("expected a string, got '" + tok + "'");
    return take();
  }
  long long integer() {
    peek();
    if (tt != Num) fail("expected a number, got '" + tok + "'");
    std::string t = take();
    char* e = nullptr;
    errno = 0;
    long long v = std::strtoll(t.c_str(), &e, 0);
    if (errno || *e) fail("bad number '" + t + "'");
    return v;
  }
  void skip_statement() {  // up to and including ';', over balanced braces
    int depth = 0;
    for (;;) {
      std::string t = take();
      if (tt == Str) continue;
      if (t == "{") ++depth;
      if (t == "}") --depth;
      if (depth <= 0 && (t == ";" || (t == "}" && depth == 0))) return;
    }
  }
  void skip_block() {  // ... { ... } with nesting
    for (;;) {
      std::string t = take();
      if (tt == Punct && t == "{") break;
    }
    int depth = 1;
    while (depth) {
      std::string t = take();
      if (tt != Punct) continue;
      if (t == "{") ++depth;
      if (t == "}") --depth;
    }
  }

  void file() {
    for (;;) {
      if (peek_type() == End) return;
      std::string t = take();
      if (t == "syntax" || t == "edition") {
        expect("=");
        std::string s = string_lit();
        if (t == "edition") mode = PField::Editions;
        else if (s == "proto3") mode = PField::Proto3;
        else if (s == "proto2") mode = PField::Proto2;
        else fail("unknown syntax '" + s + "'");
        expect(";");
      } else if (t == "package") {
        pkg = ident();
        expect(";");
      } else if (t == "import") {
        if (peek() == "public" || peek() == "weak") take();
        string_lit();
        expect(";");
      } else if (t == "option") {
        skip_statement();
      } else if (t == "message") {
        message(pkg);
      } else if (t == "enum") {
        enumeration(pkg);
      } else if (t == "service" || t == "extend") {
        skip_block();
      } else if (t != ";") {
        fail("unexpected '" + t + "'");
      }
    }
  }

  int new_message(const std::string& full) {
    if (P.msg_index.count(full) || P.enum_index.count(full)) fail("duplicate type " + full);
    int mi = static_cast<int>(P.msgs.size());
    P.msgs.emplace_back();
    P.msgs.back().name = full;
    P.msg_index.emplace(full, mi);
    return mi;
  }

  void add_field(int mi, PField f) {
    PMessage& m = P.msgs[static_cast<std::size_t>(mi)];
    if (f.number < 1 || f.number > 536870911 || (f.number >= 19000 && f.number <= 19999))
      fail("field number " + std::to_string(f.number) + " out of range");
    if (m.by_number.count(f.number)) fail("field number " + std::to_string(f.number) + " used twice in " + m.name);
    if (m.by_name.count(f.name)) fail("field " + f.name + " declared twice in " + m.name);
    if (f.json_name.empty()) f.json_name = proto_json_name(f.name);
    int fi = static_cast<int>(m.fields.size());
    m.by_number.emplace(f.number, fi);
    m.by_name.emplace(f.name, fi);
    m.by_name.emplace(f.json_name, fi);
    m.fields.push_back(std::move(f));
  }

  static PField::Kind scalar_kind(const std::string& t, bool& ok) {
    static const std::pair<const char*, PField::Kind> table[] = {
        {"double", PField::Double},   {"float", PField::Float},       {"int32", PField::Int32},
        {"int64", PField::Int64},     {"uint32", PField::UInt32},     {"uint64", PField::UInt64},
        {"sint32", PField::SInt32},   {"sint64", PField::SInt64},     {"fixed32", PField::Fixed32},
        {"fixed64", PField::Fixed64}, {"sfixed32", PField::SFixed32}, {"sfixed64", PField::SFixed64},
        {"bool", PField::Bool},       {"string", PField::String},     {"bytes", PField::Bytes}};
    for (const auto& e : table)
      if (t == e.first) {
        ok = true;
        return e.second;
      }
    ok = false;
    return PField::Named;
  }

  void set_type(PField& f, const std::string& t, const std::string& scope) {
    bool ok = false;
    f.kind = scalar_kind(t, ok);
    if (!ok) {
      f.type_name = t;
      f.scope = scope;
    }
  }

  void options(PField& f) {
    if (peek() != "[") return;
    take();
    for (;;) {
      std::string name;
      while (peek() != "=") name += take();
      take();
      std::string val;
      if (peek() == "{") {
        int depth = 0;
        do {
          std::string t = take();
          if (t == "{") ++depth;
          if (t == "}") --depth;
        } while (depth);
      } else {
        val = take();
      }
      if (name == "packed") {
        f.packed_set = true;
        f.packed_opt = val == "true";
      } else if (name == "json_name") {
        f.json_name = val;
      } else if (name == "features.repeated_field_encoding") {
        f.packed_set = true;
        f.packed_opt = val == "PACKED";
      }
      std::string t = take();
      if (t == "]") break;
      if (t != ",") fail("expected ',' or ']' in field options");
    }
  }

  void field(int mi, const std::string& full, const std::string& label, const std::string& type, bool in_oneof) {
    PField f;
    f.mode = mode;
    f.repeated = label == "repeated";
    f.optional_kw = label == "optional" || label == "required";
    f.in_oneof = in_oneof;
    if (type == "group") fail("groups are not supported");
    set_type(f, type, full);
    f.name = ident();
    expect("=");
    f.number = static_cast<int>(integer());
    options(f);
    expect(";");
    if (f.kind != PField::Named) proto_finish(f);
    add_field(mi, std::move(f));
  }

  void map_field(int mi, const std::string& full) {
    expect("<");
    std::string kt = ident();
    expect(",");
    std::string vt = ident();
    expect(">");
    PField f;
    f.mode = mode;
    f.name = ident();
    expect("=");
    f.number = static_cast<int>(integer());
    options(f);
    expect(";");
    bool ok = false;
    PField::Kind kk = scalar_kind(kt, ok);
    if (!ok || kk == PField::Double || kk == PField::Float || kk == PField::Bytes) fail("bad map key type " + kt);
    std::string entry;
    bool up = true;
    for (char c : f.name) {
      if (c == '_') {
        up = true;
        continue;
      }
      entry += up ? static_cast<char>(std::toupper(static_cast<unsigned char>(c))) : c;
      up = false;
    }
    entry += "Entry";
    int ei = new_message(full + "." + entry);
    P.msgs[static_cast<std::size_t>(ei)].map_entry = true;
    PField k;
    k.mode = PField::Proto3;
    k.name = "key";
    k.number = 1;
    k.kind = kk;
    proto_finish(k);
    add_field(ei, std::move(k));
    PField v;
    v.mode = PField::Proto3;
    v.name = "value";
    v.number = 2;
    set_type(v, vt, full);
    if (v.kind != PField::Named) proto_finish(v);
    add_field(ei, std::move(v));
    f.kind = PField::Map;
    f.repeated = true;
    f.type = ei;
    add_field(mi, std::move(f));
  }

  void message(const std::string& scope) {
    std::string name = ident();
    std::string full = scope.empty() ? name : scope + "." + name;
    int mi = new_message(full);
    expect("{");
    body(mi, full, false);
  }

  void body(int mi, const std::string& full, bool oneof) {
    for (;;) {
      std::string t = take();
      if (tt == Punct && t == "}") return;
      if (tt == Punct && t == ";") continue;
      if (tt != Ident) fail("unexpected '" + t + "'");
      if (!oneof && t == "message") {
        message(full);
      } else if (!oneof && t == "enum") {
        enumeration(full);
      } else if (t == "option" || (!oneof && (t == "reserved" || t == "extensions"))) {
        skip_statement();
      } else if (!oneof && t == "extend") {
        skip_block();
      } else if (!oneof && t == "oneof") {
        ident();
        expect("{");
        body(mi, full, true);
      } else if (!oneof && t == "map" && peek() == "<") {
        map_field(mi, full);
      } else if (!oneof && (t == "optional" || t == "required" || t == "repeated")) {
        field(mi, full, t, ident(), false);
      } else {
        field(mi, full, "", t, oneof);
      }
    }
  }

  void enumeration(const std::string& scope) {
    std::string name = ident();
    std::string full = scope.empty() ? name : scope + "." + name;
    if (P.msg_index.count(full) || P.enum_index.count(full)) fail("duplicate type " + full);
    PEnum e;
    e.name = full;
    expect("{");
    for (;;) {
      std::string t = take();
      if (tt == Punct && t == "}") break;
      if (tt == Punct && t == ";") continue;
      if (t == "option" || t == "reserved") {
        skip_statement();
        continue;
      }
      if (tt != Ident) fail("unexpected '" + t + "'");
      expect("=");
      long long v = integer();
      if (peek() == "[") {
        PField dummy;
        options(dummy);
      }
      expect(";");
      e.values.emplace_back(t, static_cast<int>(v));
    }
    int ei = static_cast<int>(P.enums.size());
    P.enum_index.emplace(full, ei);
    P.enums.push_back(std::move(e));
  }
};

// ---- wire format ----
void pb_varint(std::string& o, std::uint64_t v) {
  while (v >= 0x80) {
    o += static_cast<char>((v & 0x7f) | 0x80);
    v >>= 7;
  }
  o += static_cast<char>(v);
}
void pb_fixed(std::string& o, std::uint64_t v, int n) {
  for (int i = 0; i < n; ++i) o += static_cast<char>((v >> (8 * i)) & 0xff);
}
int pb_wire_type(PField::Kind k) {
  switch (k) {
    case PField::Double: case PField::Fixed64: case PField::SFixed64: return 1;
    case PField::Float: case PField::Fixed32: case PField::SFixed32: return 5;
    case PField::String: case PField::Bytes: case PField::Message: case PField::Map: return 2;
    default: return 0;
  }
}

struct WireIn {
  const unsigned char* base;
  const unsigned char* p;
  const unsigned char* e;
  [[noreturn]] static void bad() { throw ProtoError("protobuf: malformed wire bytes"); }
  bool done() const { return p >= e; }
  std::uint64_t varint() {
    std::uint64_t r = 0;
    for (int s = 0; s < 70; s += 7) {
      if (p >= e) bad();
      unsigned char b = *p++;
      if (s < 64) r |= static_cast<std::uint64_t>(b & 0x7f) << s;
      if (!(b & 0x80)) return r;
    }
    bad();
  }
  std::uint64_t fixed(int n) {
    if (e - p < n) bad();
    std::uint64_t r = 0;
    for (int i = 0; i < n; ++i) r |= static_cast<std::uint64_t>(p[i]) << (8 * i);
    p += n;
    return r;
  }
  std::pair<std::uint32_t, std::uint32_t> span() {  // a length-delimited field: offset from base, length
    std::uint64_t n = varint();
    if (n > static_cast<std::uint64_t>(e - p)) bad();
    std::uint32_t off = static_cast<std::uint32_t>(p - base);
    p += n;
    return {off, static_cast<std::uint32_t>(n)};
  }
  void skip(int wt, int depth = 0) {
    if (depth > kProtoMaxDepth) bad();
    switch (wt) {
      case 0: varint(); return;
      case 1: fixed(8); return;
      case 2: span(); return;
      case 5: fixed(4); return;
      case 3:
        for (;;) {
          std::uint64_t tag = varint();
          int w = static_cast<int>(tag & 7);
          if (w == 4) return;
          skip(w, depth + 1);
        }
      default: bad();
    }
  }
};

// ---- base64 (the JSON mapping of bytes) ----
std::string b64_encode(std::string_view s) {
  static const char* A = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string o;
  std::size_t i = 0;
  for (; i + 2 < s.size(); i += 3) {
    unsigned v = (static_cast<unsigned char>(s[i]) << 16) | (static_cast<unsigned char>(s[i + 1]) << 8) | static_cast<unsigned char>(s[i + 2]);
    o += A[v >> 18];
    o += A[(v >> 12) & 63];
    o += A[(v >> 6) & 63];
    o += A[v & 63];
  }
  if (i + 1 == s.size()) {
    unsigned v = static_cast<unsigned char>(s[i]) << 16;
    o += A[v >> 18];
    o += A[(v >> 12) & 63];
    o += "==";
  } else if (i + 2 == s.size()) {
    unsigned v = (static_cast<unsigned char>(s[i]) << 16) | (static_cast<unsigned char>(s[i + 1]) << 8);
    o += A[v >> 18];
    o += A[(v >> 12) & 63];
    o += A[(v >> 6) & 63];
    o += '=';
  }
  return o;
}
std::string b64_decode(std::string_view s) {  // standard or URL-safe, padding optional
  std::string o;
  unsigned acc = 0;
  int bits = 0;
  for (char c : s) {
    int v;
    if (c >= 'A' && c <= 'Z') v = c - 'A';
    else if (c >= 'a' && c <= 'z') v = c - 'a' + 26;
    else if (c >= '0' && c <= '9') v = c - '0' + 52;
    else if (c == '+' || c == '-') v = 62;
    else if (c == '/' || c == '_') v = 63;
    else if (c == '=') break;
    else throw ProtoError("protobuf: bad base64 in a bytes field");
    acc = (acc << 6) | static_cast<unsigned>(v);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      o += static_cast<char>((acc >> bits) & 0xff);
    }
  }
  return o;
}

double pb_float_value(float f) {  // the shortest decimal that reads back as the same float, as a double
  if (!std::isfinite(f)) return f;
  char b[40];
  for (int prec = 6; prec <= 9; ++prec) {
    std::snprintf(b, sizeof b, "%.*g", prec, static_cast<double>(f));
    if (std::strtof(b, nullptr) == f) break;
  }
  return std::strtod(b, nullptr);
}

// ---- values to wire bytes ----
struct ProtoEncoder {
  ProtoPool& P;
  bool json;  // the JSON mapping: bytes are base64

  [[noreturn]] void wrong(int mi, const PField& f, const char* want, const Var& v) {
    throw ProtoError("protobuf: field " + P.msgs[static_cast<std::size_t>(mi)].name + "." + f.name + ": expected " + want +
                     ", got " + v.kind_name());
  }

  std::uint64_t integer(int mi, const PField& f, const Var& v) {
    bool is_unsigned = f.kind == PField::UInt32 || f.kind == PField::UInt64 || f.kind == PField::Fixed32 || f.kind == PField::Fixed64;
    bool is32 = f.kind == PField::Int32 || f.kind == PField::UInt32 || f.kind == PField::SInt32 || f.kind == PField::Fixed32 ||
                f.kind == PField::SFixed32;
    long long i = 0;
    std::uint64_t u = 0;
    bool from_unsigned = false;
    if (v.kind() == Var::Int) {
      i = v.i();
    } else if (v.kind() == Var::Float && v.d() == std::floor(v.d()) && std::fabs(v.d()) < 9.3e18) {
      if (v.d() >= 9223372036854775808.0) {
        u = static_cast<std::uint64_t>(v.d());
        from_unsigned = true;
      } else {
        i = static_cast<long long>(v.d());
      }
    } else if (v.kind() == Var::Str && !v.s().empty()) {
      char* e = nullptr;
      errno = 0;
      if (is_unsigned && v.s()[0] != '-') {
        u = std::strtoull(v.s().c_str(), &e, 10);
        from_unsigned = true;
      } else {
        i = std::strtoll(v.s().c_str(), &e, 10);
      }
      if (errno || *e) wrong(mi, f, "an integer", v);
    } else {
      wrong(mi, f, "an integer", v);
    }
    if (from_unsigned) {
      if (!is_unsigned || (is32 && u > 0xffffffffULL)) throw ProtoError("protobuf: field " + f.name + ": integer out of range");
      return u;
    }
    if (is32) {
      if (is_unsigned ? (i < 0 || i > 0xffffffffLL) : (i < INT32_MIN || i > INT32_MAX))
        throw ProtoError("protobuf: field " + f.name + ": " + std::to_string(i) + " out of range");
    }
    return static_cast<std::uint64_t>(i);
  }

  double real(int mi, const PField& f, const Var& v) {
    if (v.kind() == Var::Float) return v.d();
    if (v.kind() == Var::Int) return static_cast<double>(v.i());
    if (v.kind() == Var::Str) {
      if (v.s() == "NaN") return std::nan("");
      if (v.s() == "Infinity") return HUGE_VAL;
      if (v.s() == "-Infinity") return -HUGE_VAL;
      char* e = nullptr;
      double d = std::strtod(v.s().c_str(), &e);
      if (!v.s().empty() && !*e) return d;
    }
    wrong(mi, f, "a number", v);
  }

  int enum_number(int mi, const PField& f, const Var& v) {
    if (v.kind() == Var::Int) {
      if (v.i() < INT32_MIN || v.i() > INT32_MAX) throw ProtoError("protobuf: field " + f.name + ": enum value out of range");
      return static_cast<int>(v.i());
    }
    if (v.kind() == Var::Str) {
      for (const auto& e : P.enums[static_cast<std::size_t>(f.type)].values)
        if (e.first == v.s()) return e.second;
      throw ProtoError("protobuf: field " + P.msgs[static_cast<std::size_t>(mi)].name + "." + f.name + ": no value " + v.s() +
                       " in enum " + P.enums[static_cast<std::size_t>(f.type)].name);
    }
    wrong(mi, f, "an enum name or number", v);
  }

  bool is_default(int mi, const PField& f, const Var& v) {
    switch (f.kind) {
      case PField::Bool: return v.kind() == Var::Bool && !v.b();
      case PField::String: case PField::Bytes: return v.kind() == Var::Str && v.s().empty();
      case PField::Double: case PField::Float: {
        if (v.kind() == Var::Int) return v.i() == 0;
        return v.kind() == Var::Float && v.d() == 0 && !std::signbit(v.d());
      }
      case PField::Enum: return enum_number(mi, f, v) == 0;
      case PField::Message: case PField::Map: case PField::Named: return false;
      default:
        if (v.kind() == Var::Int) return v.i() == 0;
        if (v.kind() == Var::Float) return v.d() == 0;
        return v.kind() == Var::Str && v.s() == "0";
    }
  }

  void payload(std::string& o, int mi, const PField& f, const Var& v, int depth) {  // the value without its tag
    switch (f.kind) {
      case PField::Double: {
        double d = real(mi, f, v);
        std::uint64_t u;
        std::memcpy(&u, &d, 8);
        pb_fixed(o, u, 8);
        return;
      }
      case PField::Float: {
        float x = static_cast<float>(real(mi, f, v));
        std::uint32_t u;
        std::memcpy(&u, &x, 4);
        pb_fixed(o, u, 4);
        return;
      }
      case PField::Int32: case PField::Int64: case PField::UInt32: case PField::UInt64:
        pb_varint(o, integer(mi, f, v));
        return;
      case PField::SInt32: {
        std::int32_t n = static_cast<std::int32_t>(integer(mi, f, v));
        pb_varint(o, (static_cast<std::uint32_t>(n) << 1) ^ static_cast<std::uint32_t>(n >> 31));
        return;
      }
      case PField::SInt64: {
        std::int64_t n = static_cast<std::int64_t>(integer(mi, f, v));
        pb_varint(o, (static_cast<std::uint64_t>(n) << 1) ^ static_cast<std::uint64_t>(n >> 63));
        return;
      }
      case PField::Fixed32: case PField::SFixed32: pb_fixed(o, integer(mi, f, v), 4); return;
      case PField::Fixed64: case PField::SFixed64: pb_fixed(o, integer(mi, f, v), 8); return;
      case PField::Bool:
        if (v.kind() != Var::Bool) wrong(mi, f, "a boolean", v);
        o += v.b() ? '\1' : '\0';
        return;
      case PField::Enum:
        pb_varint(o, static_cast<std::uint64_t>(static_cast<std::int64_t>(enum_number(mi, f, v))));
        return;
      case PField::String: {
        if (v.kind() != Var::Str) wrong(mi, f, "a string", v);
        pb_varint(o, v.s().size());
        o += v.s();
        return;
      }
      case PField::Bytes: {
        std::string b;
        if (!bytes_value(v, b)) wrong(mi, f, "a string of bytes", v);
        if (json && v.kind() == Var::Str) b = b64_decode(b);
        pb_varint(o, b.size());
        o += b;
        return;
      }
      case PField::Message: {
        std::string sub;
        message(sub, f.type, v, depth + 1);
        pb_varint(o, sub.size());
        o += sub;
        return;
      }
      default: throw ProtoError("protobuf: field " + f.name + ": cannot encode");
    }
  }

  void single(std::string& o, int mi, const PField& f, const Var& v, int depth) {
    pb_varint(o, (static_cast<std::uint64_t>(f.number) << 3) | static_cast<unsigned>(pb_wire_type(f.kind)));
    payload(o, mi, f, v, depth);
  }

  Var map_key(int ei, const PField& kf, const std::string& k) {
    if (kf.kind == PField::String) return Var::string(k);
    if (kf.kind == PField::Bool) {
      if (k == "true") return Var::boolean(true);
      if (k == "false") return Var::boolean(false);
      throw ProtoError("protobuf: map key '" + k + "' is not a boolean (" + P.msgs[static_cast<std::size_t>(ei)].name + ")");
    }
    return Var::string(k);  // an integer key, as its decimal text
  }

  void field(std::string& o, int mi, int fi, const Var& v0, int depth) {
    const PField& f = proto_field(P, mi, fi);
    Var v = deep(v0);
    if (v.kind() == Var::Nil) return;
    if (f.kind == PField::Map) {
      if (v.kind() == Var::Arr && v.a().empty()) return;
      if (v.kind() != Var::Map) wrong(mi, f, "a map", v);
      const PField& kf = proto_field(P, f.type, 0);
      const PField& vf = proto_field(P, f.type, 1);
      for (std::size_t i = 0; i < v.a().size(); ++i) {
        std::string entry;
        single(entry, f.type, kf, map_key(f.type, kf, v.keys()[i]), depth);
        Var val = deep(v.a()[i]);
        if (val.kind() != Var::Nil) single(entry, f.type, vf, val, depth);
        pb_varint(o, (static_cast<std::uint64_t>(f.number) << 3) | 2);
        pb_varint(o, entry.size());
        o += entry;
      }
      return;
    }
    if (f.repeated) {
      if (v.kind() == Var::Map && v.a().empty()) return;
      if (v.kind() != Var::Arr) wrong(mi, f, "an array", v);
      if (f.packed) {
        std::string body;
        for (const Var& e : v.a()) payload(body, mi, f, deep(e), depth);
        if (body.empty()) return;
        pb_varint(o, (static_cast<std::uint64_t>(f.number) << 3) | 2);
        pb_varint(o, body.size());
        o += body;
      } else {
        for (const Var& e : v.a()) single(o, mi, f, deep(e), depth);
      }
      return;
    }
    if (!f.presence && is_default(mi, f, v)) return;
    single(o, mi, f, v, depth);
  }

  void message(std::string& o, int mi, const Var& v0, int depth) {
    if (depth > kProtoMaxDepth) throw ProtoError("protobuf: value nested too deeply (or cyclic)");
    Var v = deep(v0);
    bool was_json = json;
    if (v.kind() == Var::Obj) {
      if (const ProtoMessage* m = ProtoPool::of(v)) {
        const ProtoPool* mp = ProtoPool::pool_of(*m);
        int mm = ProtoPool::msg_of(*m);
        if (mm < 0 || (mp == &P ? mm != mi : mp->msgs[static_cast<std::size_t>(mm)].name != P.msgs[static_cast<std::size_t>(mi)].name))
          throw ProtoError("protobuf: a " + (mm < 0 ? std::string("empty message") : mp->msgs[static_cast<std::size_t>(mm)].name) +
                           " where " + P.msgs[static_cast<std::size_t>(mi)].name + " is expected");
        o += ProtoPool::bytes_of(*m);
        return;
      }
      if (v.ci()->key == type_key<Json>()) {
        v = static_cast<const Json*>(v.ptr())->value().var();
        json = true;
      }
    }
    struct Item {
      int number, fi;
      std::size_t i;
    };
    std::vector<Item> items;
    if (v.kind() == Var::Map) {
      const PMessage& m = P.msgs[static_cast<std::size_t>(mi)];
      for (std::size_t i = 0; i < v.keys().size(); ++i) {
        auto it = m.by_name.find(v.keys()[i]);
        if (it == m.by_name.end()) throw ProtoError("protobuf: " + m.name + " has no field " + v.keys()[i]);
        items.push_back({m.fields[static_cast<std::size_t>(it->second)].number, it->second, i});
      }
    } else if (!(v.kind() == Var::Nil || (v.kind() == Var::Arr && v.a().empty()))) {
      json = was_json;
      throw ProtoError("protobuf: expected a map for " + P.msgs[static_cast<std::size_t>(mi)].name + ", got " + v.kind_name());
    }
    std::stable_sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.number < b.number; });
    for (const Item& it : items) field(o, mi, it.fi, v.a()[it.i], depth);
    json = was_json;
  }
};

// ---- wire bytes to values ----
struct ProtoDecoder {
  ProtoPool& P;
  const char* base;
  bool json;  // the JSON mapping: JSON names, 64-bit integers as strings, bytes as base64
  Impl* wrap = nullptr;  // set: message values become ProtoMessage objects over the same bytes
  const std::shared_ptr<ProtoPool>* pool_sp = nullptr;
  const std::shared_ptr<const std::string>* buf_sp = nullptr;

  Var message_value(int mi, std::uint32_t off, std::uint32_t len, int depth) {
    if (wrap) {
      std::uint32_t boff = static_cast<std::uint32_t>(base - (*buf_sp)->data());
      return wrap_new<ProtoMessage>(wrap, new ProtoMessage(ProtoPool::make(*pool_sp, *buf_sp, boff + off, len, mi)));
    }
    return message(mi, off, len, depth + 1, -1, nullptr);
  }

  Var scalar(int, const PField& f, int wt, WireIn& in, int depth, bool& ok) {
    ok = true;
    auto u64 = [&](std::uint64_t u) { return json ? Var::string(std::to_string(u)) : Var::integer(static_cast<long long>(u)); };
    auto i64 = [&](std::int64_t i) { return json ? Var::string(std::to_string(i)) : Var::integer(i); };
    auto real = [&](double d) {
      if (json && !std::isfinite(d)) return Var::string(std::isnan(d) ? "NaN" : d > 0 ? "Infinity" : "-Infinity");
      return Var::real(d);
    };
    if (wt != pb_wire_type(f.kind)) {
      ok = false;
      return Var();
    }
    switch (f.kind) {
      case PField::Double: {
        std::uint64_t u = in.fixed(8);
        double d;
        std::memcpy(&d, &u, 8);
        return real(d);
      }
      case PField::Float: {
        std::uint32_t u = static_cast<std::uint32_t>(in.fixed(4));
        float x;
        std::memcpy(&x, &u, 4);
        return real(pb_float_value(x));
      }
      case PField::Int32: return Var::integer(static_cast<std::int32_t>(in.varint()));
      case PField::Int64: return i64(static_cast<std::int64_t>(in.varint()));
      case PField::UInt32: return Var::integer(static_cast<std::uint32_t>(in.varint()));
      case PField::UInt64: return u64(in.varint());
      case PField::SInt32: {
        std::uint32_t n = static_cast<std::uint32_t>(in.varint());
        return Var::integer(static_cast<std::int32_t>((n >> 1) ^ (0u - (n & 1))));
      }
      case PField::SInt64: {
        std::uint64_t n = in.varint();
        return i64(static_cast<std::int64_t>((n >> 1) ^ (0ull - (n & 1))));
      }
      case PField::Fixed32: return Var::integer(static_cast<std::uint32_t>(in.fixed(4)));
      case PField::SFixed32: return Var::integer(static_cast<std::int32_t>(in.fixed(4)));
      case PField::Fixed64: return u64(in.fixed(8));
      case PField::SFixed64: return i64(static_cast<std::int64_t>(in.fixed(8)));
      case PField::Bool: return Var::boolean(in.varint() != 0);
      case PField::Enum: {
        int n = static_cast<std::int32_t>(in.varint());
        for (const auto& e : P.enums[static_cast<std::size_t>(f.type)].values)
          if (e.second == n) return Var::string(e.first);
        return Var::integer(n);
      }
      case PField::String: case PField::Bytes: {
        auto sp = in.span();
        std::string_view s(base + sp.first, sp.second);
        if (f.kind == PField::Bytes && json) return Var::string(b64_encode(s));
        return Var::string(std::string(s));
      }
      case PField::Message: {
        auto sp = in.span();
        return message_value(f.type, sp.first, sp.second, depth);
      }
      default: ok = false; return Var();
    }
  }

  struct Acc {
    bool present = false;
    Var single;
    std::vector<Var> items;
    std::vector<std::string> keys;
  };

  std::string map_key_text(const Var& k) {
    if (k.kind() == Var::Str) return k.s();
    if (k.kind() == Var::Bool) return k.b() ? "true" : "false";
    if (k.kind() == Var::Int) return std::to_string(k.i());
    return std::string();
  }

  // The fields present (ONLY >= 0: that field alone, into *ONE). The result is a map in declaration order.
  Var message(int mi, std::uint32_t off, std::uint32_t len, int depth, int only, Acc* one) {
    if (depth > kProtoMaxDepth) throw ProtoError("protobuf: message nested too deeply");
    const std::size_t nf = P.msgs[static_cast<std::size_t>(mi)].fields.size();
    std::vector<Acc> acc(only >= 0 ? 0 : nf);
    WireIn in{reinterpret_cast<const unsigned char*>(base), reinterpret_cast<const unsigned char*>(base) + off,
              reinterpret_cast<const unsigned char*>(base) + off + len};
    while (!in.done()) {
      std::uint64_t tag = in.varint();
      int wt = static_cast<int>(tag & 7);
      std::uint64_t num = tag >> 3;
      if (num == 0 || num > 536870911) WireIn::bad();
      const PMessage& m = P.msgs[static_cast<std::size_t>(mi)];
      auto it = m.by_number.find(static_cast<int>(num));
      if (it == m.by_number.end() || (only >= 0 && it->second != only)) {
        in.skip(wt);
        continue;
      }
      const PField& f = proto_field(P, mi, it->second);
      Acc& a = only >= 0 ? *one : acc[static_cast<std::size_t>(it->second)];
      if (f.kind == PField::Map) {
        if (wt != 2) {
          in.skip(wt);
          continue;
        }
        auto sp = in.span();
        const PField& kf = proto_field(P, f.type, 0);
        const PField& vf = proto_field(P, f.type, 1);
        Var k, v;
        bool hk = false, hv = false;
        WireIn ein{in.base, in.base + sp.first, in.base + sp.first + sp.second};
        while (!ein.done()) {
          std::uint64_t t = ein.varint();
          int w = static_cast<int>(t & 7);
          bool ok = false;
          if ((t >> 3) == 1) {
            Var x = scalar(f.type, kf, w, ein, depth, ok);
            if (ok) k = std::move(x), hk = true;
          } else if ((t >> 3) == 2) {
            Var x = scalar(f.type, vf, w, ein, depth, ok);
            if (ok) v = std::move(x), hv = true;
          }
          if (!ok) ein.skip(w);
        }
        if (!hk) k = default_of(f.type, kf);
        if (!hv) v = vf.kind == PField::Message ? Var::map({}, {}) : default_of(f.type, vf);
        a.present = true;
        a.keys.push_back(map_key_text(k));
        a.items.push_back(std::move(v));
        continue;
      }
      if (f.repeated && wt == 2 && proto_scalar_numeric(f.kind)) {  // packed (accepted whatever the declaration says)
        auto sp = in.span();
        WireIn pin{in.base, in.base + sp.first, in.base + sp.first + sp.second};
        while (!pin.done()) {
          bool ok = false;
          a.items.push_back(scalar(mi, f, pb_wire_type(f.kind), pin, depth, ok));
        }
        a.present = true;
        continue;
      }
      bool ok = false;
      Var x = scalar(mi, f, wt, in, depth, ok);
      if (!ok) {
        in.skip(wt);
        continue;
      }
      a.present = true;
      if (f.repeated) a.items.push_back(std::move(x));
      else a.single = std::move(x);  // the last one wins
    }
    if (only >= 0) return Var();
    std::vector<std::string> keys;
    std::vector<Var> vals;
    for (std::size_t i = 0; i < nf; ++i) {
      if (!acc[i].present) continue;
      const PField& f = P.msgs[static_cast<std::size_t>(mi)].fields[i];
      keys.push_back(json ? f.json_name : f.name);
      vals.push_back(field_value(f, acc[i]));
    }
    return Var::map(std::move(keys), std::move(vals));
  }

  static Var field_value(const PField& f, Acc& a) {
    if (f.kind == PField::Map) return Var::map(std::move(a.keys), std::move(a.items));
    if (f.repeated) return Var::array(std::move(a.items));
    return std::move(a.single);
  }

  Var default_of(int, const PField& f) {
    switch (f.kind) {
      case PField::Double: case PField::Float: return Var::real(0.0);
      case PField::Bool: return Var::boolean(false);
      case PField::String: case PField::Bytes: return Var::string(std::string());
      case PField::Enum: {
        const PEnum& e = P.enums[static_cast<std::size_t>(f.type)];
        if (e.values.empty()) return Var::integer(0);
        return Var::string(e.values[0].first);
      }
      case PField::Message: return Var();
      case PField::Int64: case PField::SInt64: case PField::SFixed64: case PField::UInt64: case PField::Fixed64:
        return json ? Var::string("0") : Var::integer(0);
      default: return Var::integer(0);
    }
  }
};

}  // namespace

// A field of a lazy message: the one field, scanned for.
Var proto_get(const ProtoMessage& m, std::string_view name, Impl* wrap, bool* has) {
  const std::shared_ptr<ProtoPool>& pool = ProtoPool::pool_sp(m);
  const std::shared_ptr<const std::string>& buf = ProtoPool::buf_sp(m);
  std::uint32_t off = ProtoPool::off_of(m), len = static_cast<std::uint32_t>(m.size());
  int mi = ProtoPool::msg_of(m);
  if (mi < 0) throw ProtoError("protobuf: an empty ProtoMessage");
  ProtoPool& P = *pool;
  const PMessage& msg = P.msgs[static_cast<std::size_t>(mi)];
  auto it = msg.by_name.find(std::string(name));
  if (it == msg.by_name.end()) throw ProtoError("protobuf: " + msg.name + " has no field " + std::string(name));
  int fi = it->second;
  const PField& f = proto_field(P, mi, fi);
  ProtoDecoder d{P, buf->data(), false, wrap, &pool, &buf};
  ProtoDecoder::Acc a;
  d.message(mi, off, len, 0, fi, &a);
  if (has) *has = a.present && (!f.repeated || !a.items.empty());
  if (a.present) return ProtoDecoder::field_value(f, a);
  if (f.kind == PField::Map) return Var::map({}, {});
  if (f.repeated) return Var::array({});
  if (f.presence) return Var();
  return d.default_of(mi, f);
}

}  // namespace detail

ProtoSchema::ProtoSchema() : pool_(std::make_shared<detail::ProtoPool>()) {}

ProtoSchema& ProtoSchema::add(std::string_view text) {
  detail::ProtoPool tmp = *pool_;  // all or nothing
  detail::ProtoParser ps{text, tmp, 0, 1, {}, detail::PField::Proto2, detail::ProtoParser::End, {}, false};
  ps.file();
  for (auto& m : tmp.msgs)
    for (auto& f : m.fields) detail::proto_resolve(tmp, f);  // what is known now; the rest when it is used
  *pool_ = std::move(tmp);
  return *this;
}

bool ProtoSchema::has(std::string_view type) const {
  if (!type.empty() && type[0] == '.') type.remove_prefix(1);
  return pool_->msg_index.count(std::string(type)) != 0;
}

std::vector<std::string> ProtoSchema::types() const {
  std::vector<std::string> out;
  for (const auto& m : pool_->msgs)
    if (!m.map_entry) out.push_back(m.name);
  return out;
}

std::string ProtoSchema::encode(std::string_view type, const Value& value) const {
  int mi = detail::proto_msg_index(*pool_, type);
  std::string out;
  detail::ProtoEncoder e{*pool_, false};
  e.message(out, mi, value.var(), 0);
  return out;
}

Value ProtoSchema::decode(std::string_view type, std::string_view bytes) const {
  int mi = detail::proto_msg_index(*pool_, type);
  detail::ProtoDecoder d{*pool_, bytes.data(), false};
  return Value(d.message(mi, 0, static_cast<std::uint32_t>(bytes.size()), 0, -1, nullptr));
}

ProtoMessage ProtoSchema::parse(std::string_view type, std::string bytes) const {
  int mi = detail::proto_msg_index(*pool_, type);
  if (bytes.size() > 0xffffffffu) throw ProtoError("protobuf: message too large");
  auto buf = std::make_shared<const std::string>(std::move(bytes));
  {  // check the whole message now, so that lazy reads later cannot find it malformed
    detail::ProtoDecoder d{*pool_, buf->data(), false};
    d.message(mi, 0, static_cast<std::uint32_t>(buf->size()), 0, -1, nullptr);
  }
  return detail::ProtoPool::make(pool_, buf, 0, static_cast<std::uint32_t>(buf->size()), mi);
}

std::string ProtoSchema::to_json(std::string_view type, std::string_view bytes) const {
  int mi = detail::proto_msg_index(*pool_, type);
  detail::ProtoDecoder d{*pool_, bytes.data(), true};
  detail::Var v = d.message(mi, 0, static_cast<std::uint32_t>(bytes.size()), 0, -1, nullptr);
  std::string out;
  detail::json_encode_var(out, v, 0);
  return out;
}

std::string ProtoSchema::from_json(std::string_view type, std::string_view text) const {
  int mi = detail::proto_msg_index(*pool_, type);
  detail::Var v = Json::parse(text).value().var();
  std::string out;
  detail::ProtoEncoder e{*pool_, true};
  e.message(out, mi, v, 0);
  return out;
}

const std::string& ProtoMessage::type() const {
  static const std::string none;
  return msg_ < 0 ? none : pool_->msgs[static_cast<std::size_t>(msg_)].name;
}

bool ProtoMessage::has(std::string_view field) const {
  if (msg_ < 0) return false;
  bool h = false;
  detail::proto_get(*this, field, nullptr, &h);
  return h;
}

Value ProtoMessage::get(std::string_view field) const {
  return Value(detail::proto_get(*this, field, nullptr, nullptr));
}

std::optional<ProtoMessage> ProtoMessage::message(std::string_view field) const {
  if (msg_ < 0) throw ProtoError("protobuf: an empty ProtoMessage");
  detail::ProtoPool& P = *pool_;
  auto it = P.msgs[static_cast<std::size_t>(msg_)].by_name.find(std::string(field));
  if (it == P.msgs[static_cast<std::size_t>(msg_)].by_name.end())
    throw ProtoError("protobuf: " + type() + " has no field " + std::string(field));
  const detail::PField& f = detail::proto_field(P, msg_, it->second);
  if (f.kind != detail::PField::Message || f.repeated) throw ProtoError("protobuf: " + type() + "." + f.name + " is not a message field");
  // the last occurrence, as decode reads it
  detail::WireIn in{reinterpret_cast<const unsigned char*>(buf_->data()), reinterpret_cast<const unsigned char*>(buf_->data()) + off_,
                    reinterpret_cast<const unsigned char*>(buf_->data()) + off_ + len_};
  std::optional<ProtoMessage> out;
  while (!in.done()) {
    std::uint64_t tag = in.varint();
    int wt = static_cast<int>(tag & 7);
    if (static_cast<int>(tag >> 3) == f.number && wt == 2) {
      auto sp = in.span();
      out = detail::ProtoPool::make(pool_, buf_, sp.first, sp.second, f.type);
    } else {
      in.skip(wt);
    }
  }
  return out;
}

std::vector<std::string> ProtoMessage::keys() const {
  std::vector<std::string> out;
  if (msg_ < 0) return out;
  detail::Var v = value().var();
  return v.keys();
}

Value ProtoMessage::value() const {
  if (msg_ < 0) return Value(detail::Var::map({}, {}));
  detail::ProtoDecoder d{*pool_, buf_->data(), false};
  return Value(d.message(msg_, off_, len_, 0, -1, nullptr));
}

std::string ProtoMessage::bytes() const { return std::string(detail::ProtoPool::bytes_of(*this)); }

std::string ProtoMessage::json() const {
  if (msg_ < 0) return "{}";
  detail::ProtoDecoder d{*pool_, buf_->data(), true};
  detail::Var v = d.message(msg_, off_, len_, 0, -1, nullptr);
  std::string out;
  detail::json_encode_var(out, v, 0);
  return out;
}

ProtoSchema ProtoMessage::schema() const {
  ProtoSchema s;
  if (pool_) s.pool_ = pool_;
  return s;
}

namespace detail {
struct ProtoModule {
  ProtoSchema schema;
};
std::string proto_bytes_arg(const Value& v) {  // wire bytes from a script: a string, or bytes (a JavaScript Uint8Array)
  std::string out;
  if (!bytes_value(v.var(), out))
    throw ProtoError("protobuf: expected wire bytes (a string), got " +
                     (v.var().kind() == Var::Script ? type_name_of(v.var()) : std::string(v.var().kind_name())));
  return out;
}
}  // namespace detail

Context& Context::enable_protobuf(ProtoSchema schema) {
  detail::Impl* im = impl();
  if (detail::find_class(im, detail::type_key<detail::ProtoModule>())) return *this;
  using detail::ProtoModule;
  def_class<ProtoMessage>("ProtoMessage")
      .method_fn("get", [im](const ProtoMessage& m, std::string f) -> Value {  // a message field as another ProtoMessage
        return Value(detail::proto_get(m, f, im, nullptr));
      })
      .method_fn("has", [](const ProtoMessage& m, std::string f) { return m.has(f); })
      .method_fn("keys", [](const ProtoMessage& m) { return m.keys(); })
      .method_fn("value", [](const ProtoMessage& m) { return m.value(); })
      .method_fn("bytes", [](const ProtoMessage& m) { return m.bytes(); })
      .method_fn("json", [](const ProtoMessage& m) { return m.json(); })
      .method_fn("type", [](const ProtoMessage& m) { return m.type(); })
      .method_fn("size", [](const ProtoMessage& m) { return static_cast<long long>(m.size()); });
  def_class<ProtoModule>("ProtoModule")
      .method_fn("add", [](ProtoModule& p, std::string text) { p.schema.add(text); })
      .method_fn("has", [](ProtoModule& p, std::string type) { return p.schema.has(type); })
      .method_fn("types", [](ProtoModule& p) { return p.schema.types(); })
      .method_fn("encode", [](ProtoModule& p, std::string type, Value v) { return p.schema.encode(type, v); })
      .method_fn("decode", [](ProtoModule& p, std::string type, Value b) { return p.schema.decode(type, detail::proto_bytes_arg(b)); })
      .method_fn("parse", [](ProtoModule& p, std::string type, Value b) { return p.schema.parse(type, detail::proto_bytes_arg(b)); })
      .method_fn("to_json", [](ProtoModule& p, std::string type, Value b) { return p.schema.to_json(type, detail::proto_bytes_arg(b)); })
      .method_fn("from_json", [](ProtoModule& p, std::string type, std::string text) { return p.schema.from_json(type, text); });
  detail::find_class(im, detail::type_key<ProtoModule>())->module = true;
  auto mod = std::make_shared<ProtoModule>();
  mod->schema = std::move(schema);
  im->keep.push_back(mod);
  bind("protobuf", *mod);
  return *this;
}

}  // namespace nfcpoly
