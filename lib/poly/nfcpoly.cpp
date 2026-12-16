// nfcpoly language-neutral core. See nfcpoly.hpp, nfcpoly_lang.hpp and docs/notes/poly.md.
#include "nfcpoly_lang.hpp"
#include "../ffi/nfcffi_cdef.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <climits>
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
std::vector<std::pair<std::string, std::string>>& fallbacks() {  // name -> canonical, when nothing registers name
  static std::vector<std::pair<std::string, std::string>> f;
  return f;
}
bool registered(const std::string& canonical) {
  for (auto& r : registry())
    if (r.name == canonical) return true;
  return false;
}
// The canonical name LANGUAGE resolves to, or "" when nothing serves it.
std::string resolve(std::string_view language) {
  std::string canonical;
  for (auto& a : aliases())
    if (language == a.first) canonical = a.second;
  if (!canonical.empty()) return canonical;
  for (auto& f : fallbacks())
    if (language == f.first && registered(f.second)) return f.second;
  return std::string();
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

LangFallback::LangFallback(const char* name, const char* canonical) {
  fallbacks().push_back(std::make_pair(std::string(name), std::string(canonical)));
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
  std::string canonical = resolve(language);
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
  for (auto& f : detail::fallbacks())  // a name another backend serves, when nothing registers it itself
    if (detail::resolve(f.first) == f.second && std::find(names.begin(), names.end(), f.first) == names.end())
      names.push_back(f.first);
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
  enum Mode { Plain, Five, Lines };  // RFC 8259; JSON5; JSON Lines (no line break inside a value)
  std::string_view in;
  std::size_t p = 0;
  JsonDoc* doc;
  std::unordered_map<std::string, std::uint32_t> keys;  // object keys, stored once in doc->bytes
  std::string tmp;
  Mode mode = Plain;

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
    for (;;) {
      while (p < in.size() && (in[p] == ' ' || in[p] == '\t' || in[p] == '\r' || (in[p] == '\n' && mode != Lines))) ++p;
      if (mode != Five || p >= in.size()) return;
      std::size_t n = five_space(p);
      if (n) {
        p += n;
        continue;
      }
      if (in[p] == '/' && p + 1 < in.size() && in[p + 1] == '/') {  // a comment to the end of the line
        while (p < in.size() && in[p] != '\n' && five_line_end(p) == 0) ++p;
        continue;
      }
      if (in[p] == '/' && p + 1 < in.size() && in[p + 1] == '*') {
        std::size_t e = in.find("*/", p + 2);
        if (e == std::string_view::npos) fail("unterminated comment", p);
        p = e + 2;
        continue;
      }
      return;
    }
  }
  // JSON5's other white space at q: \v, \f, and Unicode's (U+00A0, U+FEFF, U+1680, U+2000..U+200A, U+2028, U+2029,
  // U+202F, U+205F, U+3000). The length in bytes, or 0.
  std::size_t five_space(std::size_t q) const {
    auto at = [&](std::size_t k) { return k < in.size() ? static_cast<unsigned char>(in[k]) : 0u; };
    unsigned a = at(q), b = at(q + 1), c = at(q + 2);
    if (a == '\v' || a == '\f') return 1;
    if (a == 0xc2 && b == 0xa0) return 2;
    if (a == 0xef && b == 0xbb && c == 0xbf) return 3;
    if (a == 0xe1 && b == 0x9a && c == 0x80) return 3;
    if (a == 0xe2 && b == 0x80 && ((c >= 0x80 && c <= 0x8a) || c == 0xa8 || c == 0xa9 || c == 0xaf)) return 3;
    if (a == 0xe2 && b == 0x81 && c == 0x9f) return 3;
    if (a == 0xe3 && b == 0x80 && c == 0x80) return 3;
    return 0;
  }
  // A line terminator at q other than \n: \r, U+2028, U+2029. The length, or 0.
  std::size_t five_line_end(std::size_t q) const {
    if (in[q] == '\r') return 1;
    if (q + 2 < in.size() && static_cast<unsigned char>(in[q]) == 0xe2 && static_cast<unsigned char>(in[q + 1]) == 0x80 &&
        (static_cast<unsigned char>(in[q + 2]) == 0xa8 || static_cast<unsigned char>(in[q + 2]) == 0xa9))
      return 3;
    return 0;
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
  // The string at p (on the '"', or in JSON5 also a '\''), decoded into tmp.
  void string_body() {
    char q = in[p];
    std::size_t start = p++;
    tmp.clear();
    for (;;) {
      std::size_t run = p;  // copy plain runs in one go
      while (p < in.size() && in[p] != q && in[p] != '\\' && static_cast<unsigned char>(in[p]) >= 0x20 &&
             static_cast<unsigned char>(in[p]) < 0x80)
        ++p;
      tmp.append(in.data() + run, p - run);
      if (p >= in.size()) fail("unterminated string", start);
      unsigned char c = static_cast<unsigned char>(in[p]);
      if (c == static_cast<unsigned char>(q)) {
        ++p;
        return;
      }
      if (c < 0x20 && mode == Five && c != '\n' && c != '\r') {  // JSON5: only line terminators must be escaped
        tmp += static_cast<char>(c);
        ++p;
        continue;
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
        case '\'':
          if (mode != Five) fail("bad escape '\\''", p - 2);
          tmp += '\'';
          break;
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
        default:
          if (mode != Five) fail(std::string("bad escape '\\") + e + "'", p - 2);
          five_escape(e);
      }
    }
  }
  // JSON5's escapes beyond JSON's, after the backslash and E (p is past E): \v, \0, \xHH, a line continuation, and any
  // other character standing for itself (but not a digit 1-9).
  void five_escape(char e) {
    std::size_t at = p - 2;
    unsigned char u = static_cast<unsigned char>(e);
    if (e == 'v') {
      tmp += '\v';
    } else if (e == '0') {
      if (p < in.size() && std::isdigit(static_cast<unsigned char>(in[p]))) fail("bad escape '\\0' before a digit", at);
      tmp += '\0';
    } else if (e == 'x') {
      int v = 0;
      for (int k = 0; k < 2; ++k, ++p) {
        char c = p < in.size() ? in[p] : 0;
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) fail("bad \\x escape", at);
        v = v * 16 + d;
      }
      put_utf8(tmp, static_cast<unsigned>(v));
    } else if (e == '\n') {
    } else if (e == '\r') {
      if (p < in.size() && in[p] == '\n') ++p;
    } else if (e >= '1' && e <= '9') {
      fail(std::string("bad escape '\\") + e + "'", at);
    } else if (u >= 0x80) {  // a character of several bytes: U+2028 and U+2029 continue the line, others stand for themselves
      --p;
      int n = utf8_len(in, p);
      if (!n) fail("invalid UTF-8 in a string", p);
      if (five_line_end(p) != 3) tmp.append(in.data() + p, static_cast<std::size_t>(n));
      p += static_cast<std::size_t>(n);
    } else {
      tmp += e;
    }
  }
  // A JSON5 member name without quotes: an ECMAScript IdentifierName (letters, digits, $, _, \uXXXX escapes and any
  // character beyond ASCII), decoded into tmp.
  void identifier() {
    std::size_t start = p;
    tmp.clear();
    while (p < in.size()) {
      unsigned char c = static_cast<unsigned char>(in[p]);
      if (std::isalpha(c) || c == '$' || c == '_' || (p > start && std::isdigit(c))) {
        tmp += static_cast<char>(c);
        ++p;
      } else if (c == '\\' && p + 1 < in.size() && in[p + 1] == 'u') {
        put_utf8(tmp, static_cast<unsigned>(hex4(p + 2)));
        p += 6;
      } else if (c >= 0x80 && !five_space(p)) {
        int n = utf8_len(in, p);
        if (!n) fail("invalid UTF-8 in a name", p);
        tmp.append(in.data() + p, static_cast<std::size_t>(n));
        p += static_cast<std::size_t>(n);
      } else {
        break;
      }
    }
    if (p == start) unexpected();
  }
  void string_node(bool key) {
    string_body();
    tmp_node(key);
  }
  void tmp_node(bool key) {  // a string node holding tmp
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
    if (mode == Five) return number5();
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
  // A JSON5 number: a sign (+ too), Infinity, NaN, hexadecimal 0x..., a decimal point with no digits before or after it.
  void number5() {
    std::size_t start = p;
    bool neg = false;
    if (in[p] == '+' || in[p] == '-') neg = in[p++] == '-';
    auto word = [&](const char* w) {
      std::size_t n = std::strlen(w);
      if (in.substr(p, n) != w) return false;
      p += n;
      return true;
    };
    if (word("Infinity")) {
      doc->nodes[push(Json::Num)].u.d = neg ? -HUGE_VAL : HUGE_VAL;
      return;
    }
    if (word("NaN")) {
      doc->nodes[push(Json::Num)].u.d = std::nan("");
      return;
    }
    if (p + 1 < in.size() && in[p] == '0' && (in[p + 1] == 'x' || in[p + 1] == 'X')) {
      p += 2;
      std::size_t d0 = p;
      while (p < in.size() && std::isxdigit(static_cast<unsigned char>(in[p]))) ++p;
      if (p == d0) fail("bad number", start);
      std::string digits(in.data() + d0, p - d0);
      errno = 0;
      unsigned long long u = std::strtoull(digits.c_str(), nullptr, 16);
      bool fits = errno == 0 && (neg ? u <= 0x8000000000000000ull : u <= 0x7fffffffffffffffull);
      if (fits) {
        doc->nodes[push(Json::Int)].u.i = neg ? static_cast<long long>(0 - u) : static_cast<long long>(u);
      } else {
        double d = std::strtod(("0x" + digits).c_str(), nullptr);
        doc->nodes[push(Json::Num)].u.d = neg ? -d : d;
      }
      return;
    }
    std::size_t d0 = p;
    bool real = false;
    while (p < in.size() && std::isdigit(static_cast<unsigned char>(in[p]))) ++p;
    std::size_t whole = p - d0;
    if (whole > 1 && in[d0] == '0') fail("bad number (a leading zero)", start);
    std::size_t frac = 0;
    if (p < in.size() && in[p] == '.') {
      real = true;
      ++p;
      std::size_t f0 = p;
      while (p < in.size() && std::isdigit(static_cast<unsigned char>(in[p]))) ++p;
      frac = p - f0;
    }
    if (whole + frac == 0) fail("bad number", start);
    if (p < in.size() && (in[p] == 'e' || in[p] == 'E')) {
      real = true;
      ++p;
      if (p < in.size() && (in[p] == '+' || in[p] == '-')) ++p;
      if (p >= in.size() || !std::isdigit(static_cast<unsigned char>(in[p]))) fail("bad number", start);
      while (p < in.size() && std::isdigit(static_cast<unsigned char>(in[p]))) ++p;
    }
    std::string text = (neg ? "-" : "") + std::string(in.data() + d0, p - d0);
    if (!real) {
      errno = 0;
      long long v = std::strtoll(text.c_str(), nullptr, 10);
      if (errno == 0) {
        doc->nodes[push(Json::Int)].u.i = v;
        return;
      }
    }
    doc->nodes[push(Json::Num)].u.d = std::strtod(text.c_str(), nullptr);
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
            if (p < in.size() && (in[p] == '"' || (mode == Five && in[p] == '\''))) {
              string_node(true);
            } else if (mode == Five) {
              identifier();
              tmp_node(true);
            } else {
              unexpected();
            }
            ws();
            if (p >= in.size() || in[p] != ':') unexpected();
            ++p;
          }
          value(depth + 1);
          ++count;
          ws();
          if (p < in.size() && in[p] == ',') {
            ++p;
            if (mode == Five) {  // a trailing comma
              ws();
              if (p < in.size() && in[p] == (obj ? '}' : ']')) {
                ++p;
                break;
              }
            }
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
    } else if (c == '"' || (mode == Five && c == '\'')) {
      string_node(false);
    } else if (c == '-' || (c >= '0' && c <= '9') || (mode == Five && (c == '+' || c == '.' || c == 'I' || c == 'N'))) {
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

void json_number(std::string& out, double d, bool five = false) {
  if (!std::isfinite(d) && five) {
    out += std::isnan(d) ? "NaN" : d < 0 ? "-Infinity" : "Infinity";
    return;
  }
  if (!std::isfinite(d))
    throw JsonError("JSON: " + std::string(std::isnan(d) ? "NaN" : "an infinity") + " cannot be encoded (JSON5 can: encode5)");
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

// A member name in JSON5: bare when it is an identifier of ASCII letters, digits, $ and _ (not starting with a digit).
void json_key(std::string& out, std::string_view k, bool five) {
  bool bare = five && !k.empty() && !std::isdigit(static_cast<unsigned char>(k[0]));
  for (std::size_t i = 0; bare && i < k.size(); ++i) {
    unsigned char c = static_cast<unsigned char>(k[i]);
    bare = c < 0x80 && (std::isalnum(c) || c == '$' || c == '_');
  }
  if (bare) out += k;
  else json_quote(out, k);
}

std::uint32_t json_skip(const JsonDoc* d, std::uint32_t n) {
  const JNode& x = d->nodes[n];
  return x.t == Json::Arr || x.t == Json::Obj ? x.end : n + 1;
}

void json_encode_node(std::string& out, const JsonDoc* d, std::uint32_t n, bool five = false) {
  const JNode& x = d->nodes[n];
  switch (x.t) {
    case Json::Null: out += "null"; break;
    case Json::False: out += "false"; break;
    case Json::True: out += "true"; break;
    case Json::Int: out += std::to_string(x.u.i); break;
    case Json::Num: json_number(out, x.u.d, five); break;
    case Json::Str: json_quote(out, std::string_view(d->bytes.data() + x.u.s.off, x.u.s.len)); break;
    case Json::Arr:
    case Json::Obj: {
      bool obj = x.t == Json::Obj;
      out += obj ? '{' : '[';
      std::uint32_t c = n + 1;
      for (std::uint64_t k = 0; k < x.u.n; ++k) {
        if (k) out += ',';
        if (obj) {
          const JNode& k = d->nodes[c++];
          json_key(out, std::string_view(d->bytes.data() + k.u.s.off, k.u.s.len), five);
          out += ':';
        }
        json_encode_node(out, d, c, five);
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

void json_encode_var(std::string& out, const Var& v0, int depth, bool five = false) {
  if (depth > kJsonMaxDepth) throw JsonError("JSON: value nested too deeply (or cyclic)");
  Var v = deep(v0);
  switch (v.kind()) {
    case Var::Nil: out += "null"; return;
    case Var::Bool: out += v.b() ? "true" : "false"; return;
    case Var::Int: out += std::to_string(v.i()); return;
    case Var::Float: json_number(out, v.d(), five); return;
    case Var::Str: json_quote(out, v.s()); return;
    case Var::Arr:
      out += '[';
      for (std::size_t k = 0; k < v.a().size(); ++k) {
        if (k) out += ',';
        json_encode_var(out, v.a()[k], depth + 1, five);
      }
      out += ']';
      return;
    case Var::Map:
      out += '{';
      for (std::size_t k = 0; k < v.a().size(); ++k) {
        if (k) out += ',';
        json_key(out, v.keys()[k], five);
        out += ':';
        json_encode_var(out, v.a()[k], depth + 1, five);
      }
      out += '}';
      return;
    case Var::Obj:
      if (v.ci()->key == type_key<Json>()) {
        const Json* j = static_cast<const Json*>(v.ptr());
        out += five ? j->encode5() : j->encode();
        return;
      }
      throw JsonError("JSON: a " + v.ci()->name + " object cannot be encoded");
    case Var::Script: throw JsonError("JSON: a " + type_name_of(v) + " cannot be encoded");
  }
}

}  // namespace
}  // namespace detail

Json::Json(detail::JsonDoc* d, std::uint32_t n) : doc_(d), node_(n) { detail::json_ref(d); }

namespace detail {
namespace {
Json json_parse(std::string_view text, JsonParser::Mode mode) {
  JsonDoc* d = new JsonDoc;
  try {
    JsonParser ps{text, 0, d, {}, {}, mode};
    d->nodes.reserve(text.size() / 8 + 1);
    if (mode == JsonParser::Lines) {  // one array: a value per line that is not blank
      std::uint32_t root = ps.push(Json::Arr);
      std::uint64_t count = 0;
      for (;;) {
        ps.ws();
        if (ps.p >= text.size()) break;
        if (text[ps.p] == '\n') {
          ++ps.p;
          continue;
        }
        ps.value(1);
        ++count;
        ps.ws();
        if (ps.p < text.size() && text[ps.p] != '\n') ps.unexpected();
      }
      d->nodes[root].u.n = count;
      d->nodes[root].end = static_cast<std::uint32_t>(d->nodes.size());
    } else {
      ps.value(0);
      ps.ws();
      if (ps.p != text.size()) ps.unexpected();
    }
    d->nodes.shrink_to_fit();
    d->bytes.shrink_to_fit();
  } catch (...) {
    delete d;
    throw;
  }
  Json j = JsonDoc::make(d, 0);
  json_unref(d);  // j holds the only reference
  return j;
}
}  // namespace
}  // namespace detail

Json Json::parse(std::string_view text) { return detail::json_parse(text, detail::JsonParser::Plain); }
Json Json::parse_json5(std::string_view text) { return detail::json_parse(text, detail::JsonParser::Five); }
Json Json::parse_lines(std::string_view text) { return detail::json_parse(text, detail::JsonParser::Lines); }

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

std::string Json::encode5() const {
  if (!doc_) return "null";
  std::string out;
  detail::json_encode_node(out, doc_, node_, true);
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

std::string json5_encode(const Value& value) {
  std::string out;
  detail::json_encode_var(out, value.var(), 0, true);
  return out;
}

Value json5_decode(std::string_view text) { return Json::parse_json5(text).value(); }

std::string json_lines_encode(const Value& values) {
  using detail::Var;
  Var v = detail::deep(values.var());
  std::string out;
  if (v.kind() == Var::Obj && v.ci()->key == detail::type_key<Json>()) {
    const Json* j = static_cast<const Json*>(v.ptr());
    if (j->type() != Json::Arr) throw JsonError("JSON Lines: a " + std::string(j->type_name()) + " is no array of values");
    for (std::size_t k = 0; k < j->size(); ++k) out += j->at(k).encode() + "\n";
    return out;
  }
  if (v.kind() != Var::Arr) throw JsonError("JSON Lines: a " + detail::type_name_of(v) + " is no array of values");
  for (const Var& e : v.a()) {
    detail::json_encode_var(out, e, 1);
    out += '\n';
  }
  return out;
}

Value json_lines_decode(std::string_view text) { return Json::parse_lines(text).value(); }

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
      .method_fn("encode", [](detail::JsonModule&, Value v) { return json_encode(v); })
      .method_fn("decode5", [](detail::JsonModule&, std::string s) { return json5_decode(s); })
      .method_fn("parse5", [](detail::JsonModule&, std::string s) { return Json::parse_json5(s); })
      .method_fn("encode5", [](detail::JsonModule&, Value v) { return json5_encode(v); })
      .method_fn("decode_lines", [](detail::JsonModule&, std::string s) { return json_lines_decode(s); })
      .method_fn("parse_lines", [](detail::JsonModule&, std::string s) { return Json::parse_lines(s); })
      .method_fn("encode_lines", [](detail::JsonModule&, Value v) { return json_lines_encode(v); });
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

Context::FfiCallbackHook g_ffi_callback_hook = nullptr;

Value ffi_call(FfiState& st, const nfcffi::cdef::Lib& lib, const std::string& name, const std::vector<Value>& args) {
  return ffi_guard([&] {
    const nfcffi::cdef::Proto* p = st.decls.find(name);
    if (!p) throw FfiError("ffi: '" + name + "' is not declared (ffi.cdef)");
    void* fn = lib.sym(name);
    if (args.size() < p->params.size() || (!p->variadic && args.size() > p->params.size()))
      throw FfiError("ffi: " + name + " takes " + std::to_string(p->params.size()) + (p->variadic ? " or more" : "") +
                     " arguments, got " + std::to_string(args.size()));
    if (p->has_callback()) {  // compiled wrapper (nfcffi): the header is the ffi.cdef text
      if (&lib != &st.process) throw FfiError("ffi: a callback is only for a function of the program or the C library (ffi.call)");
      if (!g_ffi_callback_hook)
        throw FfiError("ffi: " + name + " takes a callback, which needs nfcffi's compiler (link lib/ffi/nfcffi_poly.cpp)");
      std::vector<Value> conv;
      conv.reserve(args.size());
      for (const Value& a : args) {
        const Var& v = a.var();
        if (v.kind() == Var::Obj && v.ci()->key == type_key<FfiBuffer>()) {
          auto* b = static_cast<FfiBuffer*>(v.ptr());
          conv.push_back(Value(Var::integer(static_cast<long long>(reinterpret_cast<std::intptr_t>(b->bytes.data())))));
        } else {
          conv.push_back(a);
        }
      }
      Value r = g_ffi_callback_hook(st.decls.source(), name, conv);
      // a char * result is a string, as for the other calls
      if (p->ret.kind == nfcffi::cdef::Type::Str && r.var().kind() == Var::Int && r.var().i() != 0)
        return Value(Var::string(reinterpret_cast<const char*>(static_cast<std::intptr_t>(r.var().i()))));
      return r;
    }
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

void Context::set_ffi_callback_hook(FfiCallbackHook hook) { detail::g_ffi_callback_hook = hook; }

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
  bool packed = false, presence = false, has_def = false;
  int type = -1;    // Enum: index in enums; Message, Map: index in msgs (Map: the entry message)
  int oneof = -1;   // the index of its oneof in the message, or -1
  std::string def;  // proto2 [default = ...], as written
};
struct PMessage {
  std::string name;  // full name
  std::vector<PField> fields;
  std::unordered_map<std::string, int> by_name;  // field names and JSON names
  std::unordered_map<int, int> by_number;
  std::vector<std::string> oneofs;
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

// ---- the well-known types (google/protobuf/*.proto), built in for `import` ----
struct WktFile {
  const char* path;
  const char* marker;  // a type the file declares: present means already added
  const char* text;
};
const WktFile* proto_wkt_file(std::string_view path) {
  static const WktFile files[] = {
      {"google/protobuf/timestamp.proto", "google.protobuf.Timestamp",
       "syntax = 'proto3'; package google.protobuf; message Timestamp { int64 seconds = 1; int32 nanos = 2; }"},
      {"google/protobuf/duration.proto", "google.protobuf.Duration",
       "syntax = 'proto3'; package google.protobuf; message Duration { int64 seconds = 1; int32 nanos = 2; }"},
      {"google/protobuf/empty.proto", "google.protobuf.Empty", "syntax = 'proto3'; package google.protobuf; message Empty {}"},
      {"google/protobuf/field_mask.proto", "google.protobuf.FieldMask",
       "syntax = 'proto3'; package google.protobuf; message FieldMask { repeated string paths = 1; }"},
      {"google/protobuf/any.proto", "google.protobuf.Any",
       "syntax = 'proto3'; package google.protobuf; message Any { string type_url = 1; bytes value = 2; }"},
      {"google/protobuf/struct.proto", "google.protobuf.Struct",
       "syntax = 'proto3'; package google.protobuf; message Struct { map<string, Value> fields = 1; }"
       " message Value { oneof kind { NullValue null_value = 1; double number_value = 2; string string_value = 3;"
       " bool bool_value = 4; Struct struct_value = 5; ListValue list_value = 6; } }"
       " enum NullValue { NULL_VALUE = 0; } message ListValue { repeated Value values = 1; }"},
      {"google/protobuf/wrappers.proto", "google.protobuf.DoubleValue",
       "syntax = 'proto3'; package google.protobuf; message DoubleValue { double value = 1; }"
       " message FloatValue { float value = 1; } message Int64Value { int64 value = 1; }"
       " message UInt64Value { uint64 value = 1; } message Int32Value { int32 value = 1; }"
       " message UInt32Value { uint32 value = 1; } message BoolValue { bool value = 1; }"
       " message StringValue { string value = 1; } message BytesValue { bytes value = 1; }"},
  };
  for (const auto& f : files)
    if (path == f.path) return &f;
  return nullptr;
}

enum class Wkt { None, Timestamp, Duration, Wrapper, Struct, Value, ListValue, FieldMask, Any };
Wkt proto_wkt(const std::string& name) {
  if (name.compare(0, 16, "google.protobuf.") != 0) return Wkt::None;
  std::string n = name.substr(16);
  if (n == "Timestamp") return Wkt::Timestamp;
  if (n == "Duration") return Wkt::Duration;
  if (n == "Struct") return Wkt::Struct;
  if (n == "Value") return Wkt::Value;
  if (n == "ListValue") return Wkt::ListValue;
  if (n == "FieldMask") return Wkt::FieldMask;
  if (n == "Any") return Wkt::Any;
  static const char* wrappers[] = {"DoubleValue", "FloatValue", "Int64Value", "UInt64Value", "Int32Value",
                                   "UInt32Value", "BoolValue",  "StringValue", "BytesValue"};
  for (const char* w : wrappers)
    if (n == w) return Wkt::Wrapper;
  return Wkt::None;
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
        if (in[p] == '\\' && p + 1 < in.size()) {
          char e = in[++p];
          ++p;
          if (e >= '0' && e <= '7') {  // octal, up to three digits
            int v = e - '0';
            for (int k = 0; k < 2 && p < in.size() && in[p] >= '0' && in[p] <= '7'; ++k) v = v * 8 + (in[p++] - '0');
            tok += static_cast<char>(v);
          } else if (e == 'x' || e == 'X') {
            int v = 0;
            for (int k = 0; k < 2 && p < in.size() && std::isxdigit(static_cast<unsigned char>(in[p])); ++k)
              v = v * 16 + (std::isdigit(static_cast<unsigned char>(in[p])) ? in[p] - '0' : (in[p] | 0x20) - 'a' + 10), ++p;
            tok += static_cast<char>(v);
          } else {
            tok += e == 'n' ? '\n' : e == 't' ? '\t' : e == 'r' ? '\r' : e == 'a' ? '\a' : e == 'b' ? '\b' : e == 'f' ? '\f'
                   : e == 'v' ? '\v' : e;
          }
          continue;
        }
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
        std::string path = string_lit();
        expect(";");
        if (const WktFile* w = proto_wkt_file(path)) {
          if (!P.msg_index.count(w->marker)) {
            ProtoParser sub{w->text, P, 0, 1, {}, PField::Proto2, End, {}, false};
            sub.file();
          }
        }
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
        if (val == "-" && tt == Punct) val += take();  // -inf
      }
      if (name == "default") {
        f.has_def = true;
        f.def = val;
      } else if (name == "packed") {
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

  void field(int mi, const std::string& full, const std::string& label, const std::string& type, int oneof) {
    PField f;
    f.mode = mode;
    f.repeated = label == "repeated";
    f.optional_kw = label == "optional" || label == "required";
    f.in_oneof = oneof >= 0;
    f.oneof = oneof;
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
    body(mi, full, -1);
  }

  void body(int mi, const std::string& full, int oneof) {  // ONEOF: the group being read, or -1
    for (;;) {
      std::string t = take();
      if (tt == Punct && t == "}") return;
      if (tt == Punct && t == ";") continue;
      if (tt != Ident) fail("unexpected '" + t + "'");
      bool top = oneof < 0;
      if (top && t == "message") {
        message(full);
      } else if (top && t == "enum") {
        enumeration(full);
      } else if (t == "option" || (top && (t == "reserved" || t == "extensions"))) {
        skip_statement();
      } else if (top && t == "extend") {
        skip_block();
      } else if (top && t == "oneof") {
        std::string name = ident();
        int g = static_cast<int>(P.msgs[static_cast<std::size_t>(mi)].oneofs.size());
        P.msgs[static_cast<std::size_t>(mi)].oneofs.push_back(name);
        expect("{");
        body(mi, full, g);
      } else if (top && t == "map" && peek() == "<") {
        map_field(mi, full);
      } else if (top && (t == "optional" || t == "required" || t == "repeated")) {
        field(mi, full, t, ident(), -1);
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

// ---- Timestamp, Duration and FieldMask in JSON ----
long long pb_days_from_civil(long long y, unsigned m, unsigned d) {  // H. Hinnant's algorithms
  y -= m <= 2;
  long long era = (y >= 0 ? y : y - 399) / 400;
  unsigned yoe = static_cast<unsigned>(y - era * 400);
  unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + static_cast<long long>(doe) - 719468;
}
void pb_civil_from_days(long long z, long long& y, unsigned& m, unsigned& d) {
  z += 719468;
  long long era = (z >= 0 ? z : z - 146096) / 146097;
  unsigned doe = static_cast<unsigned>(z - era * 146097);
  unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  y = static_cast<long long>(yoe) + era * 400;
  unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  unsigned mp = (5 * doy + 2) / 153;
  d = doy - (153 * mp + 2) / 5 + 1;
  m = mp < 10 ? mp + 3 : mp - 9;
  y += m <= 2;
}
std::string pb_nanos_text(long long nanos) {  // "", ".123", ".123456" or ".123456789"
  if (nanos == 0) return std::string();
  char b[16];
  if (nanos % 1000000 == 0) std::snprintf(b, sizeof b, ".%03lld", nanos / 1000000);
  else if (nanos % 1000 == 0) std::snprintf(b, sizeof b, ".%06lld", nanos / 1000);
  else std::snprintf(b, sizeof b, ".%09lld", nanos);
  return b;
}
constexpr long long kTsMin = -62135596800LL, kTsMax = 253402300799LL;  // 0001-01-01T00:00:00Z .. 9999-12-31T23:59:59Z
std::string pb_timestamp_text(long long secs, long long nanos) {
  if (secs < kTsMin || secs > kTsMax || nanos < 0 || nanos > 999999999) throw ProtoError("protobuf: Timestamp out of range");
  long long days = secs >= 0 ? secs / 86400 : -((-secs + 86399) / 86400);
  long long rem = secs - days * 86400;
  long long y;
  unsigned m, d;
  pb_civil_from_days(days, y, m, d);
  char b[40];
  std::snprintf(b, sizeof b, "%04lld-%02u-%02uT%02lld:%02lld:%02lld", y, m, d, rem / 3600, rem / 60 % 60, rem % 60);
  return b + pb_nanos_text(nanos) + "Z";
}
bool pb_digits(const std::string& s, std::size_t& p, int n, long long& out) {
  out = 0;
  for (int i = 0; i < n; ++i, ++p) {
    if (p >= s.size() || !std::isdigit(static_cast<unsigned char>(s[p]))) return false;
    out = out * 10 + (s[p] - '0');
  }
  return true;
}
long long pb_frac_nanos(const std::string& s, std::size_t& p, bool& ok) {  // after a '.': 1 to 9 digits
  long long n = 0;
  int k = 0;
  while (p < s.size() && std::isdigit(static_cast<unsigned char>(s[p]))) {
    if (++k > 9) ok = false;
    n = n * 10 + (s[p++] - '0');
  }
  if (k == 0) ok = false;
  for (; k < 9; ++k) n *= 10;
  return n;
}
void pb_parse_timestamp(const std::string& s, long long& secs, long long& nanos) {
  std::size_t p = 0;
  long long y = 0, mo = 0, d = 0, h = 0, mi = 0, se = 0;  // pb_digits writes them on its true paths only
  bool ok = pb_digits(s, p, 4, y) && p < s.size() && s[p++] == '-' && pb_digits(s, p, 2, mo) && p < s.size() && s[p++] == '-' &&
            pb_digits(s, p, 2, d) && p < s.size() && (s[p] == 'T' || s[p] == 't') && ++p && pb_digits(s, p, 2, h) && p < s.size() &&
            s[p++] == ':' && pb_digits(s, p, 2, mi) && p < s.size() && s[p++] == ':' && pb_digits(s, p, 2, se);
  nanos = 0;
  if (ok && p < s.size() && s[p] == '.') nanos = pb_frac_nanos(s, ++p, ok);
  long long off = 0;
  if (ok && p < s.size() && (s[p] == 'Z' || s[p] == 'z')) {
    ++p;
  } else if (ok && p < s.size() && (s[p] == '+' || s[p] == '-')) {
    int sign = s[p++] == '-' ? -1 : 1;
    long long oh = 0, om = 0;
    ok = pb_digits(s, p, 2, oh) && p < s.size() && s[p++] == ':' && pb_digits(s, p, 2, om);
    off = sign * (oh * 3600 + om * 60);
  } else {
    ok = false;
  }
  if (!ok || p != s.size() || mo < 1 || mo > 12 || d < 1 || d > 31 || h > 23 || mi > 59 || se > 59)
    throw ProtoError("protobuf: bad Timestamp '" + s + "'");
  secs = pb_days_from_civil(y, static_cast<unsigned>(mo), static_cast<unsigned>(d)) * 86400 + h * 3600 + mi * 60 + se - off;
  if (secs < kTsMin || secs > kTsMax) throw ProtoError("protobuf: Timestamp out of range");
}
constexpr long long kDurMax = 315576000000LL;
std::string pb_duration_text(long long secs, long long nanos) {
  if (secs < -kDurMax || secs > kDurMax || nanos < -999999999 || nanos > 999999999 || (secs > 0 && nanos < 0) || (secs < 0 && nanos > 0))
    throw ProtoError("protobuf: Duration out of range");
  bool neg = secs < 0 || nanos < 0;
  return (neg ? "-" : "") + std::to_string(secs < 0 ? -secs : secs) + pb_nanos_text(nanos < 0 ? -nanos : nanos) + "s";
}
void pb_parse_duration(const std::string& s, long long& secs, long long& nanos) {
  std::size_t p = 0;
  bool neg = p < s.size() && s[p] == '-';
  if (neg) ++p;
  bool ok = p < s.size() && std::isdigit(static_cast<unsigned char>(s[p]));
  secs = 0;
  while (ok && p < s.size() && std::isdigit(static_cast<unsigned char>(s[p]))) {
    secs = secs * 10 + (s[p++] - '0');
    if (secs > kDurMax) ok = false;
  }
  nanos = 0;
  if (ok && p < s.size() && s[p] == '.') nanos = pb_frac_nanos(s, ++p, ok);
  if (!ok || p + 1 != s.size() || s[p] != 's') throw ProtoError("protobuf: bad Duration '" + s + "'");
  if (neg) secs = -secs, nanos = -nanos;
}
std::string pb_snake(const std::string& camel) {  // fooBar -> foo_bar (a FieldMask path)
  std::string out;
  for (char c : camel) {
    if (std::isupper(static_cast<unsigned char>(c))) out += '_', out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    else out += c;
  }
  return out;
}
const Var* pb_member(const Var& m, const char* key) {
  if (m.kind() != Var::Map) return nullptr;
  for (std::size_t i = 0; i < m.keys().size(); ++i)
    if (m.keys()[i] == key) return &m.a()[i];
  return nullptr;
}
long long pb_int_of(const Var* v) {
  if (!v) return 0;
  if (v->kind() == Var::Int) return v->i();
  if (v->kind() == Var::Str) return std::strtoll(v->s().c_str(), nullptr, 10);
  if (v->kind() == Var::Float) return static_cast<long long>(v->d());
  return 0;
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

  bool null_is_value(const PField& f) {  // JSON null for a google.protobuf.Value is NullValue, not "absent"
    return json && f.kind == PField::Message && proto_wkt(P.msgs[static_cast<std::size_t>(f.type)].name) == Wkt::Value;
  }

  void field(std::string& o, int mi, int fi, const Var& v0, int depth) {
    const PField& f = proto_field(P, mi, fi);
    Var v = deep(v0);
    if (v.kind() == Var::Nil && !null_is_value(f)) return;
    if (f.kind == PField::Map) {
      if (v.kind() == Var::Arr && v.a().empty()) return;
      if (v.kind() != Var::Map) wrong(mi, f, "a map", v);
      const PField& kf = proto_field(P, f.type, 0);
      const PField& vf = proto_field(P, f.type, 1);
      for (std::size_t i = 0; i < v.a().size(); ++i) {
        std::string entry;
        single(entry, f.type, kf, map_key(f.type, kf, v.keys()[i]), depth);
        Var val = deep(v.a()[i]);
        if (val.kind() != Var::Nil || null_is_value(vf)) single(entry, f.type, vf, val, depth);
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
    if (json) {
      Wkt w = proto_wkt(P.msgs[static_cast<std::size_t>(mi)].name);
      if (w != Wkt::None) v = wkt_from_json(mi, w, v, depth);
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
    {  // at most one member of a oneof
      const PMessage& m = P.msgs[static_cast<std::size_t>(mi)];
      std::vector<int> seen(m.oneofs.size(), -1);
      for (const Item& it : items) {
        const PField& f = m.fields[static_cast<std::size_t>(it.fi)];
        if (f.oneof < 0 || deep(v.a()[it.i]).kind() == Var::Nil) continue;
        int& s = seen[static_cast<std::size_t>(f.oneof)];
        if (s >= 0)
          throw ProtoError("protobuf: " + m.name + ": oneof " + m.oneofs[static_cast<std::size_t>(f.oneof)] + " has both " +
                           m.fields[static_cast<std::size_t>(s)].name + " and " + f.name);
        s = it.fi;
      }
    }
    for (const Item& it : items) field(o, mi, it.fi, v.a()[it.i], depth);
    json = was_json;
  }

  // A well-known type's JSON form as the map of its fields (which the encoder then reads in JSON mode).
  Var wkt_from_json(int mi, Wkt w, const Var& v, int depth) {
    const std::string& name = P.msgs[static_cast<std::size_t>(mi)].name;
    auto one = [](const char* k, Var x) { return Var::map({k}, {std::move(x)}); };
    switch (w) {
      case Wkt::Timestamp:
      case Wkt::Duration: {
        if (v.kind() != Var::Str) break;
        long long secs, nanos;
        if (w == Wkt::Timestamp) pb_parse_timestamp(v.s(), secs, nanos);
        else pb_parse_duration(v.s(), secs, nanos);
        return Var::map({"seconds", "nanos"}, {Var::integer(secs), Var::integer(nanos)});
      }
      case Wkt::FieldMask: {
        if (v.kind() != Var::Str) break;
        std::vector<Var> paths;
        std::size_t p = 0;
        while (!v.s().empty() && p <= v.s().size()) {
          std::size_t c = v.s().find(',', p);
          if (c == std::string::npos) c = v.s().size();
          paths.push_back(Var::string(pb_snake(v.s().substr(p, c - p))));
          p = c + 1;
        }
        return one("paths", Var::array(std::move(paths)));
      }
      case Wkt::Wrapper:
        if (v.kind() == Var::Map) break;
        return one("value", v);
      case Wkt::Struct:
        if (v.kind() == Var::Arr && v.a().empty()) return Var::map({}, {});
        if (v.kind() != Var::Map) throw ProtoError("protobuf: a google.protobuf.Struct is a JSON object, got " + std::string(v.kind_name()));
        return one("fields", v);
      case Wkt::ListValue:
        if (v.kind() == Var::Map && v.a().empty()) return Var::map({}, {});
        if (v.kind() != Var::Arr) throw ProtoError("protobuf: a google.protobuf.ListValue is a JSON array, got " + std::string(v.kind_name()));
        return one("values", v);
      case Wkt::Value:
        switch (v.kind()) {
          case Var::Nil: return one("nullValue", Var::integer(0));
          case Var::Bool: return one("boolValue", v);
          case Var::Int: return one("numberValue", Var::real(static_cast<double>(v.i())));
          case Var::Float: return one("numberValue", v);
          case Var::Str: return one("stringValue", v);
          case Var::Arr: return one("listValue", v);
          case Var::Map: return one("structValue", v);
          default: throw ProtoError("protobuf: a " + std::string(v.kind_name()) + " is not a google.protobuf.Value");
        }
      case Wkt::Any: {
        const Var* t = pb_member(v, "@type");
        if (!t) {
          if (v.kind() == Var::Map && v.a().empty()) return v;
          break;
        }
        if (t->kind() != Var::Str) throw ProtoError("protobuf: Any: @type is not a string");
        std::string url = t->s();
        std::size_t slash = url.rfind('/');
        int ti = proto_msg_index(P, slash == std::string::npos ? url : url.substr(slash + 1));
        Var body;
        if (proto_wkt(P.msgs[static_cast<std::size_t>(ti)].name) != Wkt::None) {
          const Var* b = pb_member(v, "value");
          body = b ? *b : Var();
        } else {
          std::vector<std::string> keys;
          std::vector<Var> vals;
          for (std::size_t i = 0; i < v.keys().size(); ++i)
            if (v.keys()[i] != "@type") keys.push_back(v.keys()[i]), vals.push_back(v.a()[i]);
          body = Var::map(std::move(keys), std::move(vals));
        }
        std::string bytes;
        message(bytes, ti, body, depth + 1);
        return Var::map({"typeUrl", "value"}, {Var::string(url), Var::string(b64_encode(bytes))});
      }
      default: break;
    }
    if (v.kind() == Var::Map || v.kind() == Var::Nil) return v;  // the message's own fields
    throw ProtoError("protobuf: a " + std::string(v.kind_name()) + " is not the JSON form of " + name);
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
      if (json && d == std::floor(d) && std::fabs(d) < 9007199254740992.0 && !(d == 0 && std::signbit(d)))
        return Var::integer(static_cast<long long>(d));  // JSON writes 1, not 1.0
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
    std::vector<std::pair<std::uint32_t, std::uint32_t>> spans;  // a singular message field: every occurrence, merged
  };

  // A message field that occurs more than once is the merge of its occurrences: their bytes, concatenated.
  Var merged(int mi, const std::vector<std::pair<std::uint32_t, std::uint32_t>>& spans, int depth) {
    if (spans.size() == 1) return message_value(mi, spans[0].first, spans[0].second, depth);
    std::string cat;
    for (const auto& sp : spans) cat.append(base + sp.first, sp.second);
    if (wrap) {
      auto nb = std::make_shared<const std::string>(std::move(cat));
      return wrap_new<ProtoMessage>(wrap, new ProtoMessage(ProtoPool::make(*pool_sp, nb, 0, static_cast<std::uint32_t>(nb->size()), mi)));
    }
    ProtoDecoder sub{P, cat.data(), json};
    return sub.message(mi, 0, static_cast<std::uint32_t>(cat.size()), depth + 1, -1, nullptr);
  }

  Var finish(const PField& f, Acc& a, int depth) {
    if (!a.spans.empty()) return merged(f.type, a.spans, depth);
    return field_value(f, a);
  }

  // A well-known type in its JSON form.
  Var wkt_json(int mi, Wkt w, std::uint32_t off, std::uint32_t len, int depth) {
    if (w == Wkt::Timestamp || w == Wkt::Duration || w == Wkt::FieldMask || w == Wkt::Any) {
      bool was = json;
      json = false;
      Var p = message(mi, off, len, depth, -1, nullptr, true);
      json = was;
      if (w == Wkt::Timestamp) return Var::string(pb_timestamp_text(pb_int_of(pb_member(p, "seconds")), pb_int_of(pb_member(p, "nanos"))));
      if (w == Wkt::Duration) return Var::string(pb_duration_text(pb_int_of(pb_member(p, "seconds")), pb_int_of(pb_member(p, "nanos"))));
      if (w == Wkt::FieldMask) {
        std::string out;
        if (const Var* paths = pb_member(p, "paths"))
          for (const Var& x : paths->a()) {
            if (!out.empty()) out += ',';
            out += proto_json_name(x.s());
          }
        return Var::string(out);
      }
      const Var* url = pb_member(p, "type_url");
      if (!url || url->s().empty()) return Var::map({}, {});
      std::size_t slash = url->s().rfind('/');
      int ti = proto_msg_index(P, slash == std::string::npos ? url->s() : url->s().substr(slash + 1));
      const Var* val = pb_member(p, "value");
      std::string bytes = val ? val->s() : std::string();
      ProtoDecoder sub{P, bytes.data(), true};
      Var body = sub.message(ti, 0, static_cast<std::uint32_t>(bytes.size()), depth + 1, -1, nullptr);
      std::vector<std::string> keys{"@type"};
      std::vector<Var> vals{*url};
      if (body.kind() == Var::Map && proto_wkt(P.msgs[static_cast<std::size_t>(ti)].name) == Wkt::None) {
        for (std::size_t i = 0; i < body.keys().size(); ++i) keys.push_back(body.keys()[i]), vals.push_back(body.a()[i]);
      } else {
        keys.push_back("value");
        vals.push_back(std::move(body));
      }
      return Var::map(std::move(keys), std::move(vals));
    }
    Var j = message(mi, off, len, depth, -1, nullptr, true);
    switch (w) {
      case Wkt::Wrapper: {
        const Var* v = pb_member(j, "value");
        return v ? *v : default_of(mi, proto_field(P, mi, 0));
      }
      case Wkt::Struct: {
        const Var* v = pb_member(j, "fields");
        return v ? *v : Var::map({}, {});
      }
      case Wkt::ListValue: {
        const Var* v = pb_member(j, "values");
        return v ? *v : Var::array({});
      }
      case Wkt::Value:
        if (j.keys().empty() || j.keys()[0] == "nullValue") return Var();
        return j.a()[0];
      default: return j;
    }
  }

  std::string map_key_text(const Var& k) {
    if (k.kind() == Var::Str) return k.s();
    if (k.kind() == Var::Bool) return k.b() ? "true" : "false";
    if (k.kind() == Var::Int) return std::to_string(k.i());
    return std::string();
  }

  // The fields present (ONLY >= 0: that field alone, into *ONE). The result is a map in declaration order.
  Var message(int mi, std::uint32_t off, std::uint32_t len, int depth, int only, Acc* one, bool raw = false) {
    if (depth > kProtoMaxDepth) throw ProtoError("protobuf: message nested too deeply");
    if (json && only < 0 && !raw) {
      Wkt w = proto_wkt(P.msgs[static_cast<std::size_t>(mi)].name);
      if (w != Wkt::None) return wkt_json(mi, w, off, len, depth);
    }
    const int only_oneof = only >= 0 ? P.msgs[static_cast<std::size_t>(mi)].fields[static_cast<std::size_t>(only)].oneof : -1;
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
        // another member of the oneof being read clears it
        if (only_oneof >= 0 && it != m.by_number.end() && m.fields[static_cast<std::size_t>(it->second)].oneof == only_oneof) *one = Acc();
        in.skip(wt);
        continue;
      }
      const PField& f = proto_field(P, mi, it->second);
      Acc& a = only >= 0 ? *one : acc[static_cast<std::size_t>(it->second)];
      if (f.oneof >= 0 && only < 0)  // a oneof member clears the others: the last one set wins
        for (std::size_t j = 0; j < nf; ++j)
          if (static_cast<int>(j) != it->second && m.fields[j].oneof == f.oneof) acc[j] = Acc();
      if (f.kind == PField::Message && !f.repeated && wt == 2) {
        a.spans.push_back(in.span());
        a.present = true;
        continue;
      }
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
      vals.push_back(finish(f, acc[i], depth));
    }
    return Var::map(std::move(keys), std::move(vals));
  }

  static Var field_value(const PField& f, Acc& a) {
    if (f.kind == PField::Map) return Var::map(std::move(a.keys), std::move(a.items));
    if (f.repeated) return Var::array(std::move(a.items));
    return std::move(a.single);
  }

  Var default_of(int, const PField& f) {
    if (f.has_def) {  // proto2 [default = ...]
      const std::string& t = f.def;
      switch (f.kind) {
        case PField::Double: case PField::Float: {
          double d = t == "inf" ? HUGE_VAL : t == "-inf" ? -HUGE_VAL : t == "nan" ? std::nan("") : std::strtod(t.c_str(), nullptr);
          if (json && !std::isfinite(d)) return Var::string(std::isnan(d) ? "NaN" : d > 0 ? "Infinity" : "-Infinity");
          return Var::real(d);
        }
        case PField::Bool: return Var::boolean(t == "true");
        case PField::String: return Var::string(t);
        case PField::Bytes: return Var::string(json ? b64_encode(t) : t);
        case PField::Enum: return Var::string(t);
        case PField::UInt64: case PField::Fixed64: {
          std::uint64_t u = std::strtoull(t.c_str(), nullptr, 0);
          return json ? Var::string(std::to_string(u)) : Var::integer(static_cast<long long>(u));
        }
        case PField::Int64: case PField::SInt64: case PField::SFixed64: {
          long long i = std::strtoll(t.c_str(), nullptr, 0);
          return json ? Var::string(std::to_string(i)) : Var::integer(i);
        }
        case PField::Message: case PField::Map: case PField::Named: break;
        default: return Var::integer(static_cast<long long>(std::strtoll(t.c_str(), nullptr, 0)));
      }
    }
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
  if (a.present) return d.finish(f, a, 0);
  if (f.kind == PField::Map) return Var::map({}, {});
  if (f.has_def) return d.default_of(mi, f);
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
  // every occurrence, merged (and cleared by a later member of its oneof), as decode reads it
  detail::ProtoDecoder d{P, buf_->data(), false};
  detail::ProtoDecoder::Acc a;
  d.message(msg_, off_, len_, 0, it->second, &a);
  if (a.spans.empty()) return std::nullopt;
  if (a.spans.size() == 1) return detail::ProtoPool::make(pool_, buf_, a.spans[0].first, a.spans[0].second, f.type);
  std::string cat;
  for (const auto& sp : a.spans) cat.append(buf_->data() + sp.first, sp.second);
  auto nb = std::make_shared<const std::string>(std::move(cat));
  return detail::ProtoPool::make(pool_, nb, 0, static_cast<std::uint32_t>(nb->size()), f.type);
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


// ---- FlatBuffers -----------------------------------------------------------------------------------------------------
// The schema language and the binary format of google/flatbuffers (docs/notes/poly.md, "FlatBuffers"), with no flatc. A
// buffer is built front to back: a table's vtable, then the table, then what its offsets point to, so every uoffset_t
// points forward as the format requires; identical vtables are shared. Reading checks every offset against the buffer.
namespace detail {

enum FK : unsigned char { FBool, FI8, FU8, FI16, FU16, FI32, FU32, FI64, FU64, FF32, FF64, FString, FStruct, FTable, FUnion };
constexpr unsigned kFlatSize[] = {1, 1, 1, 2, 2, 4, 4, 8, 8, 4, 8};
constexpr const char* kFlatName[] = {"bool", "byte", "ubyte", "short", "ushort", "int", "uint", "long", "ulong", "float",
                                     "double", "string", "struct", "table", "union"};
inline bool flat_scalar(FK k) { return k <= FF64; }

struct FType {
  FK k = FI32;
  std::string ref, ns;  // a struct, table, union or enum by name as written, and the namespace it was written in
  int obj = -1;         // a struct or a table
  int en = -1;          // an enum (of a scalar) or a union
  bool utype = false;   // the type field of a union
};

struct FField {
  std::string name;
  FType t;  // the field's type, or for a vector or an array the element's
  bool vec = false;
  std::uint32_t len = 0;  // a fixed array [T:N] (in a struct)
  int id = -1, slot = 0;
  bool deprecated = false, required = false, optional = false;
  bool has_def = false, def_float = false;
  long long di = 0;
  double dd = 0;
  std::string def_name;    // an enum value's name, or true / false
  std::uint32_t off = 0;   // in a struct
  int type_field = -1;     // a union value: the index of its _type field
};

struct FObject {
  std::string name, ns;
  bool is_struct = false;
  std::vector<FField> decl;    // as declared
  std::vector<FField> fields;  // ready: types resolved, a union split into its _type field and its value, slots set
  std::map<std::string, int> by_name;
  std::uint32_t force_align = 0, size = 0, align = 1;
  int state = 0;  // 0: as declared, 1: being made ready, 2: ready
};

struct FEnum {
  std::string name, ns;
  FK under = FI32;
  bool is_union = false, bit_flags = false;
  std::vector<std::string> names;
  std::vector<long long> vals;
  std::vector<FType> members;  // a union: the table of each value (0: NONE)
};

struct FlatPool {
  std::vector<FObject> objs;
  std::vector<FEnum> enums;
  std::map<std::string, int> obj_index, enum_index;
  FType root;  // root_type
  std::string ident;

  static FlatTable make(const std::shared_ptr<FlatPool>& p, const std::shared_ptr<const std::string>& b, std::uint32_t pos,
                        int obj, bool root) {
    FlatTable t;
    t.pool_ = p;
    t.buf_ = b;
    t.pos_ = pos;
    t.obj_ = obj;
    t.root_ = root;
    return t;
  }
  static const std::shared_ptr<FlatPool>& pool_of(const FlatTable& t) { return t.pool_; }
  static const std::shared_ptr<const std::string>& buf_of(const FlatTable& t) { return t.buf_; }
  static std::uint32_t pos_of(const FlatTable& t) { return t.pos_; }
  static int obj_of(const FlatTable& t) { return t.obj_; }
};

namespace {

[[noreturn]] void flat_fail(const std::string& m) { throw FlatError("flatbuffers: " + m); }

bool flat_resolve(FlatPool& P, FType& t) {
  if (t.ref.empty() || t.obj >= 0 || t.en >= 0) return true;
  std::string ns = t.ns;
  for (;;) {
    std::string full = ns.empty() ? t.ref : ns + "." + t.ref;
    auto o = P.obj_index.find(full);
    if (o != P.obj_index.end()) {
      if (t.utype) flat_fail("the type of a union field is no union: " + t.ref);
      t.obj = o->second;
      t.k = P.objs[static_cast<std::size_t>(t.obj)].is_struct ? FStruct : FTable;
      return true;
    }
    auto e = P.enum_index.find(full);
    if (e != P.enum_index.end()) {
      t.en = e->second;
      const FEnum& en = P.enums[static_cast<std::size_t>(t.en)];
      t.k = t.utype ? FU8 : en.is_union ? FUnion : en.under;
      return true;
    }
    if (ns.empty()) return false;
    std::size_t dot = ns.rfind('.');
    ns = dot == std::string::npos ? "" : ns.substr(0, dot);
  }
}

void flat_need(FlatPool& P, FType& t) {
  if (!flat_resolve(P, t)) flat_fail("unknown type " + t.ref);
}

void flat_ready(FlatPool& P, int oi);

// The size and alignment of an element of type T inline (in a struct, a vector, or a table).
void flat_elem(FlatPool& P, const FType& t, std::uint32_t& size, std::uint32_t& align) {
  if (flat_scalar(t.k)) {
    size = align = kFlatSize[t.k];
  } else if (t.k == FStruct) {
    flat_ready(P, t.obj);
    size = P.objs[static_cast<std::size_t>(t.obj)].size;
    align = P.objs[static_cast<std::size_t>(t.obj)].align;
  } else {
    size = align = 4;  // an offset
  }
}

std::uint32_t align_up(std::uint32_t v, std::uint32_t a) { return (v + a - 1) / a * a; }

void flat_ready(FlatPool& P, int oi) {
  FObject& o = P.objs[static_cast<std::size_t>(oi)];
  if (o.state == 2) return;
  if (o.state == 1) flat_fail("struct " + o.name + " contains itself");
  o.state = 1;
  std::vector<FField> out;
  bool ids = false;
  for (const FField& f : o.decl) ids = ids || f.id >= 0;
  int next = 0;
  for (FField f : o.decl) {
    flat_need(P, f.t);
    if (ids && f.id < 0) flat_fail(o.name + "." + f.name + " needs an id: the other fields have one");
    if (o.is_struct && !flat_scalar(f.t.k) && f.t.k != FStruct) flat_fail("a struct holds scalars and structs: " + o.name + "." + f.name);
    if (!o.is_struct && f.len) flat_fail("a fixed array is for structs: " + o.name + "." + f.name);
    if (f.t.k == FUnion) {
      if (f.vec) flat_fail("vectors of unions are not supported: " + o.name + "." + f.name);
      FField ty;
      ty.name = f.name + "_type";
      ty.t = f.t;
      ty.t.utype = true;
      ty.t.k = FU8;
      ty.deprecated = f.deprecated;
      ty.slot = ids ? f.id - 1 : next++;
      if (ty.slot < 0) flat_fail("the id of a union field is at least 1: " + o.name + "." + f.name);
      out.push_back(ty);
      f.type_field = static_cast<int>(out.size()) - 1;
    }
    f.slot = ids ? f.id : next++;
    out.push_back(f);
  }
  if (!o.is_struct) {
    std::set<int> seen;
    for (const FField& f : out)
      if (!seen.insert(f.slot).second) flat_fail("two fields of " + o.name + " have the id " + std::to_string(f.slot));
    if (ids) {  // flatc's rule: the ids are 0 to n-1, and the fields are in id order from then on
      if (!out.empty() && *seen.rbegin() != static_cast<int>(out.size()) - 1)
        flat_fail("the ids of " + o.name + " are not 0 to " + std::to_string(out.size() - 1) + " (a union takes two)");
      std::vector<int> at(out.size());
      for (std::size_t k = 0; k < out.size(); ++k) at[static_cast<std::size_t>(out[k].slot)] = static_cast<int>(k);
      std::vector<FField> sorted;
      for (int k : at) sorted.push_back(out[static_cast<std::size_t>(k)]);
      for (FField& f : sorted)
        if (f.type_field >= 0) f.type_field = out[static_cast<std::size_t>(f.type_field)].slot;
      out = std::move(sorted);
    }
  } else {
    std::uint32_t cur = 0, al = 1;
    for (FField& f : out) {
      std::uint32_t sz, a;
      flat_elem(P, f.t, sz, a);
      cur = align_up(cur, a);
      f.off = cur;
      cur += sz * (f.len ? f.len : 1);
      al = std::max(al, a);
    }
    al = std::max(al, o.force_align);
    if (out.empty()) flat_fail("struct " + o.name + " has no fields");
    o.align = al;
    o.size = align_up(cur, al);
  }
  o.fields = std::move(out);
  o.by_name.clear();
  for (std::size_t k = 0; k < o.fields.size(); ++k) o.by_name[o.fields[k].name] = static_cast<int>(k);
  o.state = 2;
}

// ---- the schema text ----
struct FlatParser {
  std::string_view in;
  FlatPool& P;
  std::size_t p = 0;
  int line = 1;
  std::string ns;

  [[noreturn]] void fail(const std::string& m) { flat_fail(m + " at line " + std::to_string(line)); }
  void ws() {
    for (;;) {
      while (p < in.size() && std::isspace(static_cast<unsigned char>(in[p]))) line += in[p++] == '\n';
      if (p + 1 < in.size() && in[p] == '/' && in[p + 1] == '/') {
        while (p < in.size() && in[p] != '\n') ++p;
      } else if (p + 1 < in.size() && in[p] == '/' && in[p + 1] == '*') {
        std::size_t e = in.find("*/", p + 2);
        if (e == std::string_view::npos) fail("unterminated comment");
        for (; p < e + 2; ++p) line += in[p] == '\n';
      } else {
        return;
      }
    }
  }
  bool peek(char c) {
    ws();
    return p < in.size() && in[p] == c;
  }
  bool eat(char c) {
    if (!peek(c)) return false;
    ++p;
    return true;
  }
  void expect(char c) {
    if (!eat(c)) fail(std::string("expected '") + c + "'");
  }
  std::string ident() {
    ws();
    std::size_t s = p;
    while (p < in.size() && (std::isalnum(static_cast<unsigned char>(in[p])) || in[p] == '_')) ++p;
    if (p == s || std::isdigit(static_cast<unsigned char>(in[s]))) fail("expected a name");
    return std::string(in.substr(s, p - s));
  }
  std::string qname() {
    std::string n = ident();
    while (peek('.')) {
      ++p;
      n += "." + ident();
    }
    return n;
  }
  std::string str() {
    ws();
    if (p >= in.size() || in[p] != '"') fail("expected a string");
    std::size_t s = ++p;
    while (p < in.size() && in[p] != '"' && in[p] != '\n') ++p;
    if (p >= in.size() || in[p] != '"') fail("unterminated string");
    return std::string(in.substr(s, p++ - s));
  }
  // a constant: a number, a name (true, an enum value, nan, inf), or a string
  std::string constant() {
    ws();
    if (peek('"')) return str();
    std::size_t s = p;
    while (p < in.size() && (std::isalnum(static_cast<unsigned char>(in[p])) || std::strchr("_.+-", in[p]))) ++p;
    if (p == s) fail("expected a value");
    return std::string(in.substr(s, p - s));
  }
  std::string full(const std::string& name) const { return ns.empty() ? name : ns + "." + name; }
  std::map<std::string, std::string> attributes() {
    std::map<std::string, std::string> a;
    if (!eat('(')) return a;
    if (eat(')')) return a;
    do {
      std::string k = peek('"') ? str() : ident();
      a[k] = eat(':') ? constant() : "";
    } while (eat(','));
    expect(')');
    return a;
  }
  static bool scalar_name(const std::string& n, FK& k) {
    static const std::pair<const char*, FK> names[] = {
        {"bool", FBool},   {"byte", FI8},     {"ubyte", FU8},     {"short", FI16},  {"ushort", FU16},   {"int", FI32},
        {"uint", FU32},    {"long", FI64},    {"ulong", FU64},    {"float", FF32},  {"double", FF64},   {"int8", FI8},
        {"uint8", FU8},    {"int16", FI16},   {"uint16", FU16},   {"int32", FI32},  {"uint32", FU32},   {"int64", FI64},
        {"uint64", FU64},  {"float32", FF32}, {"float64", FF64},  {"string", FString}};
    for (auto& x : names)
      if (n == x.first) {
        k = x.second;
        return true;
      }
    return false;
  }
  void type(FField& f) {
    bool bracket = eat('[');
    std::string n = qname();
    if (!scalar_name(n, f.t.k)) {
      f.t.ref = n;
      f.t.ns = ns;
    }
    if (bracket) {
      if (eat(':')) {
        std::string c = constant();
        long long v = std::strtoll(c.c_str(), nullptr, 0);
        if (v <= 0 || v > 0xffff) fail("bad array length " + c);
        f.len = static_cast<std::uint32_t>(v);
      } else {
        f.vec = true;
      }
      expect(']');
    }
  }
  void number_default(FField& f, const std::string& c) {
    f.has_def = true;
    if (c == "true" || c == "false") {
      f.di = c == "true";
      return;
    }
    char* e = nullptr;
    errno = 0;
    long long v = std::strtoll(c.c_str(), &e, 0);
    if (errno == 0 && e && *e == 0) {
      f.di = v;
      f.dd = static_cast<double>(v);
      return;
    }
    if (c[0] == '-' || c[0] == '+' || c[0] == '.' || std::isdigit(static_cast<unsigned char>(c[0])) || c == "nan" ||
        c == "inf" || c == "infinity") {
      e = nullptr;
      double d = std::strtod(c.c_str(), &e);
      if (e && *e == 0) {
        f.def_float = true;
        f.dd = d;
        return;
      }
      fail("bad default value " + c);
    }
    f.def_name = c;  // an enum value, resolved when the field is used
  }
  void object(bool is_struct) {
    FObject o;
    o.name = full(ident());
    o.ns = ns;
    o.is_struct = is_struct;
    if (P.obj_index.count(o.name) || P.enum_index.count(o.name)) fail("redefinition of " + o.name);
    auto a = attributes();
    if (a.count("force_align")) o.force_align = static_cast<std::uint32_t>(std::strtoul(a["force_align"].c_str(), nullptr, 0));
    expect('{');
    std::set<std::string> names;
    while (!eat('}')) {
      FField f;
      f.name = ident();
      if (!names.insert(f.name).second) fail("field " + f.name + " declared twice");
      expect(':');
      type(f);
      if (eat('=')) {
        std::string c = constant();
        if (c == "null") f.optional = true;
        else number_default(f, c);
      }
      auto fa = attributes();
      if (fa.count("id")) f.id = static_cast<int>(std::strtol(fa["id"].c_str(), nullptr, 0));
      f.deprecated = fa.count("deprecated") != 0;
      f.required = fa.count("required") != 0;
      expect(';');
      o.decl.push_back(std::move(f));
    }
    P.obj_index[o.name] = static_cast<int>(P.objs.size());
    P.objs.push_back(std::move(o));
  }
  void enumeration(bool is_union) {
    FEnum e;
    e.name = full(ident());
    e.ns = ns;
    e.is_union = is_union;
    if (P.obj_index.count(e.name) || P.enum_index.count(e.name)) fail("redefinition of " + e.name);
    if (is_union) {
      e.under = FU8;
      e.names.push_back("NONE");
      e.vals.push_back(0);
      e.members.emplace_back();
    } else {
      expect(':');
      std::string u = qname();
      if (!scalar_name(u, e.under) || e.under == FString || e.under == FF32 || e.under == FF64 || e.under == FBool)
        fail("an enum's type is an integer type: " + u);
    }
    auto a = attributes();
    e.bit_flags = a.count("bit_flags") != 0;
    expect('{');
    long long next = is_union ? 1 : 0;  // a union's 0 is NONE
    while (!eat('}')) {
      std::string n = qname();
      FType m;
      if (is_union) {
        if (eat(':')) {  // alias: Type
          m.ref = qname();
        } else {
          m.ref = n;
          std::size_t dot = n.rfind('.');
          if (dot != std::string::npos) n = n.substr(dot + 1);
        }
        m.ns = ns;
      }
      long long v = next;
      if (eat('=')) {
        std::string c = constant();
        errno = 0;
        char* end = nullptr;
        v = std::strtoll(c.c_str(), &end, 0);
        if (errno || !end || *end) fail("bad enum value " + c);
      }
      for (const std::string& x : e.names)
        if (x == n) fail("enum value " + n + " declared twice");
      e.names.push_back(n);
      e.vals.push_back(e.bit_flags ? (v >= 0 && v < 64 ? static_cast<long long>(1ull << v) : (fail("bad bit"), 0)) : v);
      if (is_union) e.members.push_back(m);
      next = v + 1;
      if (!eat(',')) {
        expect('}');
        break;
      }
    }
    P.enum_index[e.name] = static_cast<int>(P.enums.size());
    P.enums.push_back(std::move(e));
  }
  void skip_block() {
    expect('{');
    int depth = 1;
    while (p < in.size() && depth) {
      if (in[p] == '{') ++depth;
      else if (in[p] == '}') --depth;
      line += in[p++] == '\n';
    }
  }
  void file() {
    for (;;) {
      ws();
      if (p >= in.size()) return;
      std::string w = ident();
      if (w == "namespace") {
        ns = peek(';') ? "" : qname();
        expect(';');
      } else if (w == "include" || w == "native_include" || w == "file_extension") {
        str();
        expect(';');
      } else if (w == "attribute") {
        if (peek('"')) str();
        else ident();
        expect(';');
      } else if (w == "root_type") {
        P.root = FType();
        P.root.ref = qname();
        P.root.ns = ns;
        expect(';');
      } else if (w == "file_identifier") {
        std::string s = str();
        if (s.size() != 4) fail("a file_identifier is 4 characters");
        P.ident = s;
        expect(';');
      } else if (w == "table" || w == "struct") {
        object(w == "struct");
      } else if (w == "enum" || w == "union") {
        enumeration(w == "union");
      } else if (w == "rpc_service") {
        ident();
        skip_block();
      } else {
        fail("unexpected " + w);
      }
    }
  }
};

int flat_type(FlatPool& P, std::string_view type, bool table_only = true) {
  int oi = -1;
  if (type.empty()) {
    if (P.root.ref.empty()) flat_fail("the schema has no root_type");
    flat_need(P, P.root);
    oi = P.root.obj;
  } else {
    if (type[0] == '.') type.remove_prefix(1);
    auto it = P.obj_index.find(std::string(type));
    if (it == P.obj_index.end()) flat_fail("unknown type " + std::string(type));
    oi = it->second;
  }
  if (oi < 0 || (table_only && P.objs[static_cast<std::size_t>(oi)].is_struct))
    flat_fail(std::string(type.empty() ? P.root.ref : std::string(type)) + " is no table");
  flat_ready(P, oi);
  return oi;
}

const FEnum* flat_enum(const FlatPool& P, const FType& t) { return t.en >= 0 ? &P.enums[static_cast<std::size_t>(t.en)] : nullptr; }

Var flat_plain(const Var& v0) {  // a value to encode: a Json or FlatTable object as plain values
  Var v = deep(v0);
  if (v.kind() == Var::Obj && v.ci()->key == type_key<Json>()) return static_cast<const Json*>(v.ptr())->value().var();
  if (v.kind() == Var::Obj && v.ci()->key == type_key<FlatTable>()) return static_cast<const FlatTable*>(v.ptr())->value().var();
  return v;
}

const Var* flat_member(const Var& map, const std::string& key) {
  for (std::size_t k = 0; k < map.keys().size(); ++k)
    if (map.keys()[k] == key) {
      const Var* x = &map.a()[k];
      return deep(*x).kind() == Var::Nil ? nullptr : x;
    }
  return nullptr;
}

long long flat_int_text(const std::string& s, bool is_unsigned, const std::string& what) {
  std::size_t k = 0;
  bool neg = !s.empty() && s[0] == '-' && !is_unsigned;
  if (neg) ++k;
  if (k == s.size()) flat_fail(what + ": expected a number, got a string");
  unsigned long long u = 0;
  const unsigned long long cap = neg ? 9223372036854775808ULL : is_unsigned ? ~0ULL : 9223372036854775807ULL;
  for (; k < s.size(); ++k) {
    if (s[k] < '0' || s[k] > '9') flat_fail(what + ": expected a number, got a string");
    unsigned d = static_cast<unsigned>(s[k] - '0');
    if (u > (cap - d) / 10) flat_fail(what + ": " + s + " is out of range for " + (is_unsigned ? "ulong" : "long"));
    u = u * 10 + d;
  }
  return neg ? static_cast<long long>(0 - u) : static_cast<long long>(u);
}

// ---- building ----
struct FlatEncoder {
  FlatPool& P;
  std::string out;
  std::map<std::string, std::size_t> vtables;
  int depth = 0;
  std::size_t minalign = 4;  // the largest alignment used: the buffer's length is padded to it, as flatc pads it

  void pad(std::size_t a) {
    if (a > minalign) minalign = a;
    while (out.size() % a) out += '\0';
  }
  void put(std::size_t at, const void* src, std::size_t n) { std::memcpy(&out[at], src, n); }
  void put_u32(std::size_t at, std::uint32_t v) { put(at, &v, 4); }
  void put_offset(std::size_t at, std::size_t target) {
    if (target - at > 0x7fffffffu) flat_fail("the buffer is larger than 2 GiB");
    put_u32(at, static_cast<std::uint32_t>(target - at));
  }

  long long enum_value(const FEnum& e, const std::string& s, const std::string& what) {
    if (e.bit_flags) {  // "A B" or "A|B"
      long long v = 0;
      std::size_t i = 0;
      while (i < s.size()) {
        while (i < s.size() && (s[i] == ' ' || s[i] == '|')) ++i;
        std::size_t j = i;
        while (j < s.size() && s[j] != ' ' && s[j] != '|') ++j;
        if (j > i) v |= enum_value_1(e, s.substr(i, j - i), what);
        i = j;
      }
      return v;
    }
    return enum_value_1(e, s, what);
  }
  long long enum_value_1(const FEnum& e, const std::string& s, const std::string& what) {
    std::string n = s;
    std::size_t dot = n.rfind('.');  // Color.Red
    if (dot != std::string::npos && n.compare(0, dot, e.name.substr(e.name.rfind('.') + 1)) == 0) n = n.substr(dot + 1);
    for (std::size_t k = 0; k < e.names.size(); ++k)
      if (e.names[k] == n) return e.vals[k];
    flat_fail(what + ": " + e.name + " has no value " + s);
  }
  // The scalar V of type T into DST (8 bytes at most), little-endian.
  void scalar(const FType& t, const Var& v0, char* dst, const std::string& what) {
    Var v = deep(v0);
    const FEnum* e = flat_enum(P, t);
    long long i = 0;
    double d = 0;
    bool real = false;
    switch (v.kind()) {
      case Var::Bool: i = v.b(); break;
      case Var::Int: i = v.i(); break;
      case Var::Float:
        d = v.d();
        real = true;
        break;
      case Var::Str:
        if (!e && (t.k == FI64 || t.k == FU64)) {  // a 64-bit integer as decimal text, as protobuf's JSON writes one
          i = flat_int_text(v.s(), t.k == FU64, what);
          break;
        }
        if (!e) flat_fail(what + ": expected a number, got a string");
        i = enum_value(*e, v.s(), what);
        break;
      default: flat_fail(what + ": expected a number, got " + type_name_of(v));
    }
    if (t.k == FF32 || t.k == FF64) {
      if (!real) d = static_cast<double>(i);
      if (t.k == FF32) {
        float f = static_cast<float>(d);
        std::memcpy(dst, &f, 4);
      } else {
        std::memcpy(dst, &d, 8);
      }
      return;
    }
    if (real) {
      if (d != std::floor(d) || !(d >= -9223372036854775808.0 && d < 18446744073709551616.0))
        flat_fail(what + ": expected an integer, got " + std::to_string(d));
      i = d >= 9223372036854775808.0 ? static_cast<long long>(static_cast<unsigned long long>(d)) : static_cast<long long>(d);
    }
    static const long long lo[] = {0, -128, 0, -32768, 0, -2147483648LL, 0, LLONG_MIN, LLONG_MIN};
    static const long long hi[] = {1, 127, 255, 32767, 65535, 2147483647LL, 4294967295LL, LLONG_MAX, LLONG_MAX};
    if (t.k != FU64 && t.k != FI64 && (i < lo[t.k] || i > hi[t.k]))
      flat_fail(what + ": " + std::to_string(i) + " is out of range for " + kFlatName[t.k]);
    if (t.k == FBool) i = i != 0;
    std::uint64_t u = static_cast<std::uint64_t>(i);
    std::memcpy(dst, &u, kFlatSize[t.k]);  // little-endian
  }
  void default_bytes(const FField& f, char* dst) {
    std::memset(dst, 0, 8);
    if (!f.has_def) return;
    Var v = !f.def_name.empty() ? Var::string(f.def_name) : f.def_float ? Var::real(f.dd) : Var::integer(f.di);
    scalar(f.t, v, dst, "the default of " + f.name);
  }

  void structure(int oi, const Var& v0, std::size_t at, const std::string& what) {
    const FObject& o = P.objs[static_cast<std::size_t>(oi)];
    Var v = flat_plain(v0);
    if (v.kind() != Var::Map) flat_fail(what + ": struct " + o.name + " needs a map, got " + type_name_of(v));
    for (const std::string& k : v.keys())
      if (!o.by_name.count(k)) flat_fail(what + ": " + o.name + " has no field " + k);
    for (const FField& f : o.fields) {
      const Var* x = flat_member(v, f.name);
      std::string w = what + "." + f.name;
      if (!x) flat_fail(w + " is missing (a struct has every field)");
      std::uint32_t es, ea;
      flat_elem(P, f.t, es, ea);
      if (!f.len) {
        element(f.t, *x, at + f.off, w);
        continue;
      }
      Var a = flat_plain(*x);
      if (a.kind() != Var::Arr || a.a().size() != f.len) flat_fail(w + ": expected an array of " + std::to_string(f.len));
      for (std::uint32_t k = 0; k < f.len; ++k) element(f.t, a.a()[k], at + f.off + k * es, w + "[" + std::to_string(k) + "]");
    }
  }
  void element(const FType& t, const Var& v, std::size_t at, const std::string& what) {  // a scalar or a struct, inline
    if (t.k == FStruct) {
      structure(t.obj, v, at, what);
    } else {
      char b[8];
      scalar(t, v, b, what);
      put(at, b, kFlatSize[t.k]);
    }
  }

  std::size_t string(const Var& v0, const std::string& what) {
    Var v = deep(v0);
    std::string s;
    if (v.kind() == Var::Str) s = v.s();
    else if (!bytes_value(v, s)) flat_fail(what + ": expected a string, got " + type_name_of(v));
    pad(4);
    std::size_t at = out.size();
    std::uint32_t n = static_cast<std::uint32_t>(s.size());
    out.append(reinterpret_cast<const char*>(&n), 4);
    out += s;
    out += '\0';
    return at;
  }

  std::size_t vector(const FType& t, const Var& v0, const std::string& what) {
    Var v = flat_plain(v0);
    std::string raw;
    if ((t.k == FU8 || t.k == FI8) && !flat_enum(P, t) && (v.kind() == Var::Str || (v.kind() == Var::Script && bytes_value(v, raw)))) {
      if (v.kind() == Var::Str) raw = v.s();
      pad(4);
      std::size_t at = out.size();
      std::uint32_t n = static_cast<std::uint32_t>(raw.size());
      out.append(reinterpret_cast<const char*>(&n), 4);
      out += raw;
      return at;
    }
    if (v.kind() != Var::Arr) flat_fail(what + ": expected an array, got " + type_name_of(v));
    std::uint32_t es, ea;
    flat_elem(P, t, es, ea);
    std::uint32_t al = std::max(ea, 4u);
    pad(4);
    while ((out.size() + 4) % al) out.append(4, '\0');
    std::size_t at = out.size();
    std::uint32_t n = static_cast<std::uint32_t>(v.a().size());
    out.append(reinterpret_cast<const char*>(&n), 4);
    out.append(static_cast<std::size_t>(n) * es, '\0');
    for (std::uint32_t k = 0; k < n; ++k) {
      std::size_t ep = at + 4 + static_cast<std::size_t>(k) * es;
      std::string w = what + "[" + std::to_string(k) + "]";
      if (t.k == FString) put_offset(ep, string(v.a()[k], w));
      else if (t.k == FTable) put_offset(ep, table(t.obj, v.a()[k], w));
      else element(t, v.a()[k], ep, w);
    }
    return at;
  }

  std::size_t table(int oi, const Var& v0, const std::string& what) {
    if (++depth > 64) flat_fail(what + ": nested too deeply");
    flat_ready(P, oi);
    const FObject& o = P.objs[static_cast<std::size_t>(oi)];
    Var v = flat_plain(v0);
    if (v.kind() != Var::Map) flat_fail(what + ": table " + o.name + " needs a map, got " + type_name_of(v));
    for (const std::string& k : v.keys())
      if (!o.by_name.count(k)) flat_fail(what + ": " + o.name + " has no field " + k);
    struct Item {
      const FField* f;
      const Var* v;
      std::uint32_t size, align, off;
      int member;  // a union value: the table
      char b[8];
    };
    std::vector<Item> items;
    for (const FField& f : o.fields) {
      const Var* x = flat_member(v, f.name);
      std::string w = what + "." + f.name;
      if (!x) {
        if (f.required) flat_fail(w + " is required");
        continue;
      }
      if (f.deprecated) flat_fail(w + " is deprecated");
      Item it{&f, x, 4, 4, 0, -1, {}};
      if (f.vec || f.t.k == FString || f.t.k == FTable) {
      } else if (f.t.k == FUnion) {
        const FField& tf = o.fields[static_cast<std::size_t>(f.type_field)];
        const Var* tv = flat_member(v, tf.name);
        if (!tv) flat_fail(w + " needs " + tf.name + ", the member's type");
        char b[8] = {};
        scalar(tf.t, *tv, b, what + "." + tf.name);
        unsigned m = static_cast<unsigned char>(b[0]);
        const FEnum& e = P.enums[static_cast<std::size_t>(f.t.en)];
        std::size_t mi = 0;
        while (mi < e.vals.size() && e.vals[mi] != static_cast<long long>(m)) ++mi;
        if (mi == 0 || mi >= e.vals.size()) flat_fail(w + ": no member of " + e.name + " has the value " + std::to_string(m));
        FType mt = e.members[mi];
        flat_need(P, mt);
        if (mt.k != FTable) flat_fail(w + ": a union member is a table: " + mt.ref);
        it.member = mt.obj;
      } else if (f.t.k == FStruct) {
        flat_ready(P, f.t.obj);
        it.size = P.objs[static_cast<std::size_t>(f.t.obj)].size;
        it.align = P.objs[static_cast<std::size_t>(f.t.obj)].align;
      } else {
        scalar(f.t, *x, it.b, w);
        char d[8];
        default_bytes(f, d);
        if (!f.optional && std::memcmp(it.b, d, kFlatSize[f.t.k]) == 0) continue;  // the default: left out
        it.size = it.align = kFlatSize[f.t.k];
      }
      items.push_back(it);
    }
    std::stable_sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.size > b.size; });
    std::uint32_t cur = 4, al = 4;
    int slots = 0;
    for (Item& it : items) {
      cur = align_up(cur, it.align);
      it.off = cur;
      cur += it.size;
      al = std::max(al, it.align);
      slots = std::max(slots, it.f->slot + 1);
    }
    if (cur > 0xffff) flat_fail(what + ": table " + o.name + " is larger than 64 KiB inline");
    std::string vt(4 + 2 * static_cast<std::size_t>(slots), '\0');
    auto put16 = [&](std::size_t at, std::uint32_t x) {
      std::uint16_t h = static_cast<std::uint16_t>(x);
      std::memcpy(&vt[at], &h, 2);
    };
    put16(0, static_cast<std::uint32_t>(vt.size()));
    put16(2, cur);
    for (const Item& it : items) put16(4 + 2 * static_cast<std::size_t>(it.f->slot), it.off);
    std::size_t vpos;
    auto found = vtables.find(vt);
    if (found != vtables.end()) {
      vpos = found->second;
    } else {
      pad(2);
      vpos = out.size();
      out += vt;
      vtables.emplace(vt, vpos);
    }
    pad(al);
    std::size_t t = out.size();
    out.append(cur, '\0');
    std::int32_t so = static_cast<std::int32_t>(t - vpos);
    put(t, &so, 4);
    for (const Item& it : items) {
      const FField& f = *it.f;
      if (!f.vec && flat_scalar(f.t.k)) put(t + it.off, it.b, it.size);
      else if (!f.vec && f.t.k == FStruct) structure(f.t.obj, *it.v, t + it.off, what + "." + f.name);
    }
    for (const Item& it : items) {
      const FField& f = *it.f;
      std::string w = what + "." + f.name;
      std::size_t at = t + it.off;
      if (f.vec) put_offset(at, vector(f.t, *it.v, w));
      else if (f.t.k == FString) put_offset(at, string(*it.v, w));
      else if (f.t.k == FTable) put_offset(at, table(f.t.obj, *it.v, w));
      else if (f.t.k == FUnion) put_offset(at, table(it.member, *it.v, w));
    }
    --depth;
    return t;
  }
};

// ---- reading ----
struct FlatReader {
  FlatPool& P;
  std::string_view b;
  Impl* wrap = nullptr;  // set: tables become FlatTable objects over the same bytes
  const std::shared_ptr<FlatPool>* pool_sp = nullptr;
  const std::shared_ptr<const std::string>* buf_sp = nullptr;
  int depth = 0;

  [[noreturn]] static void bad(const char* what) { flat_fail(std::string("a bad buffer (") + what + ")"); }
  template <class T>
  T rd(std::size_t at) const {
    if (at > b.size() || b.size() - at < sizeof(T)) bad("an offset past the end");
    T v;
    std::memcpy(&v, b.data() + at, sizeof v);
    return v;
  }
  std::size_t deref(std::size_t at) const {
    std::size_t r = at + rd<std::uint32_t>(at);
    if (r >= b.size()) bad("an offset past the end");
    return r;
  }
  std::size_t root() const {
    if (b.size() < 8) bad("shorter than a root offset and a table");
    return deref(0);
  }
  // the position of SLOT in the table at T, or 0 when the field is absent
  std::size_t field(std::size_t t, int slot) const {
    long long vt = static_cast<long long>(t) - rd<std::int32_t>(t);
    if (vt < 0 || static_cast<std::size_t>(vt) + 4 > b.size()) bad("a vtable outside the buffer");
    std::size_t v = static_cast<std::size_t>(vt);
    std::uint16_t vs = rd<std::uint16_t>(v), ts = rd<std::uint16_t>(v + 2);
    if (vs < 4 || (vs & 1) || v + vs > b.size()) bad("a vtable outside the buffer");
    if (4 + 2 * static_cast<std::size_t>(slot) + 2 > vs) return 0;
    std::uint16_t off = rd<std::uint16_t>(v + 4 + 2 * static_cast<std::size_t>(slot));
    if (!off) return 0;
    if (off >= ts || t + ts > b.size()) bad("a field outside its table");
    return t + off;
  }

  Var scalar(const FType& t, std::size_t at) const {
    long long i = 0;
    switch (t.k) {
      case FBool: return Var::boolean(rd<std::uint8_t>(at) != 0);
      case FI8: i = rd<std::int8_t>(at); break;
      case FU8: i = rd<std::uint8_t>(at); break;
      case FI16: i = rd<std::int16_t>(at); break;
      case FU16: i = rd<std::uint16_t>(at); break;
      case FI32: i = rd<std::int32_t>(at); break;
      case FU32: i = rd<std::uint32_t>(at); break;
      case FI64: i = rd<std::int64_t>(at); break;
      case FU64: i = static_cast<long long>(rd<std::uint64_t>(at)); break;  // past 2^63: wraps, as in Lua
      case FF32: return Var::real(pb_float_value(rd<float>(at)));  // 0.1, not 0.10000000149011612, as flatc writes it
      case FF64: return Var::real(rd<double>(at));
      default: bad("a scalar of no scalar type");
    }
    return enum_var(t, i);
  }
  Var enum_var(const FType& t, long long i) const {
    const FEnum* e = flat_enum(P, t);
    if (!e) return Var::integer(i);
    for (std::size_t k = 0; k < e->vals.size(); ++k)
      if (e->vals[k] == i) return Var::string(e->names[k]);
    if (e->bit_flags && i) {
      std::string s;
      unsigned long long rest = static_cast<unsigned long long>(i);
      for (std::size_t k = 0; k < e->vals.size(); ++k) {
        unsigned long long bit = static_cast<unsigned long long>(e->vals[k]);
        if (bit && (rest & bit) == bit) {
          s += (s.empty() ? "" : " ") + e->names[k];
          rest &= ~bit;
        }
      }
      if (!rest) return Var::string(s);
    }
    return Var::integer(i);
  }
  Var structure(int oi, std::size_t at) {
    flat_ready(P, oi);
    const FObject& o = P.objs[static_cast<std::size_t>(oi)];
    if (at + o.size > b.size()) bad("a struct past the end");
    std::vector<std::string> keys;
    std::vector<Var> vals;
    for (const FField& f : o.fields) {
      keys.push_back(f.name);
      if (!f.len) {
        vals.push_back(element(f.t, at + f.off));
        continue;
      }
      std::uint32_t es, ea;
      flat_elem(P, f.t, es, ea);
      std::vector<Var> a;
      for (std::uint32_t k = 0; k < f.len; ++k) a.push_back(element(f.t, at + f.off + k * es));
      vals.push_back(Var::array(std::move(a)));
    }
    return Var::map(std::move(keys), std::move(vals));
  }
  Var element(const FType& t, std::size_t at) { return t.k == FStruct ? structure(t.obj, at) : scalar(t, at); }
  Var string(std::size_t at) const {
    std::size_t s = deref(at);
    std::uint32_t n = rd<std::uint32_t>(s);
    if (b.size() - s - 4 < n) bad("a string past the end");
    return Var::string(std::string(b.substr(s + 4, n)));
  }
  Var table_var(int oi, std::size_t t) {
    flat_ready(P, oi);
    if (wrap) return wrap_new<FlatTable>(wrap, new FlatTable(FlatPool::make(*pool_sp, *buf_sp, static_cast<std::uint32_t>(t), oi, false)));
    return table(oi, t);
  }
  Var vector(const FType& t, std::size_t at) {
    std::size_t v = deref(at);
    std::uint32_t n = rd<std::uint32_t>(v);
    std::uint32_t es, ea;
    flat_elem(P, t, es, ea);
    if ((b.size() - v - 4) / es < n) bad("a vector past the end");
    std::vector<Var> out;
    out.reserve(n);
    for (std::uint32_t k = 0; k < n; ++k) {
      std::size_t ep = v + 4 + static_cast<std::size_t>(k) * es;
      if (t.k == FString) out.push_back(string(ep));
      else if (t.k == FTable) out.push_back(table_var(t.obj, deref(ep)));
      else out.push_back(element(t, ep));
    }
    return Var::array(std::move(out));
  }
  // field FI of the table OI at T, present at POS
  Var value(int oi, std::size_t t, int fi, std::size_t pos) {
    if (++depth > 64) bad("nested too deeply");
    const FObject& o = P.objs[static_cast<std::size_t>(oi)];
    const FField& f = o.fields[static_cast<std::size_t>(fi)];
    Var r;
    if (f.vec) {
      r = vector(f.t, pos);
    } else if (f.t.k == FString) {
      r = string(pos);
    } else if (f.t.k == FTable) {
      r = table_var(f.t.obj, deref(pos));
    } else if (f.t.k == FUnion) {
      const FField& tf = o.fields[static_cast<std::size_t>(f.type_field)];
      std::size_t tp = field(t, tf.slot);
      long long m = tp ? rd<std::uint8_t>(tp) : 0;
      const FEnum& e = P.enums[static_cast<std::size_t>(f.t.en)];
      std::size_t mi = 0;
      while (mi < e.vals.size() && e.vals[mi] != m) ++mi;
      if (mi == 0 || mi >= e.vals.size()) {
        r = Var();
      } else {
        FType mt = e.members[mi];
        flat_need(P, mt);
        r = table_var(mt.obj, deref(pos));
      }
    } else {
      r = element(f.t, pos);
    }
    --depth;
    return r;
  }
  Var absent(const FField& f) {
    if (f.vec || f.t.k == FString || f.t.k == FTable || f.t.k == FUnion || f.t.k == FStruct || f.optional) return Var();
    if (!f.has_def) return f.t.k == FBool ? Var::boolean(false) : f.t.k == FF32 || f.t.k == FF64 ? Var::real(0) : enum_var(f.t, 0);
    if (!f.def_name.empty()) {  // an enum value's name: through its bytes
      FlatEncoder e{P, {}, {}, 0};
      char d[8] = {};
      e.default_bytes(f, d);
      FlatReader r{P, std::string_view(d, 8), nullptr, nullptr, nullptr, 0};
      return r.scalar(f.t, 0);
    }
    if (f.t.k == FBool) return Var::boolean(f.di != 0);
    if (f.t.k == FF32 || f.t.k == FF64) {
      double d = f.def_float ? f.dd : static_cast<double>(f.di);
      return Var::real(f.t.k == FF32 ? pb_float_value(static_cast<float>(d)) : d);
    }
    return enum_var(f.t, f.di);
  }
  Var table(int oi, std::size_t t) {
    if (++depth > 64) bad("nested too deeply");
    flat_ready(P, oi);
    const FObject& o = P.objs[static_cast<std::size_t>(oi)];
    std::vector<std::string> keys;
    std::vector<Var> vals;
    for (std::size_t k = 0; k < o.fields.size(); ++k) {
      const FField& f = o.fields[k];
      std::size_t pos = field(t, f.slot);
      if (!pos) continue;
      keys.push_back(f.name);
      vals.push_back(value(oi, t, static_cast<int>(k), pos));
    }
    --depth;
    return Var::map(std::move(keys), std::move(vals));
  }
};

std::string flat_bytes_arg(const Value& v) {  // a buffer from a script: a string, or bytes (a JavaScript Uint8Array)
  std::string out;
  if (!bytes_value(v.var(), out))
    flat_fail("expected a buffer (a string), got " +
              (v.var().kind() == Var::Script ? type_name_of(v.var()) : std::string(v.var().kind_name())));
  return out;
}

}  // namespace

// A field of a FlatTable: absent reads as its default. WRAP set: tables become FlatTable objects.
Var flat_get(const FlatTable& t, std::string_view name, Impl* wrap, bool* has) {
  int oi = FlatPool::obj_of(t);
  if (oi < 0) flat_fail("an empty FlatTable");
  const std::shared_ptr<FlatPool>& pool = FlatPool::pool_of(t);
  const std::shared_ptr<const std::string>& buf = FlatPool::buf_of(t);
  FlatPool& P = *pool;
  const FObject& o = P.objs[static_cast<std::size_t>(oi)];
  auto it = o.by_name.find(std::string(name));
  if (it == o.by_name.end()) flat_fail(o.name + " has no field " + std::string(name));
  const FField& f = o.fields[static_cast<std::size_t>(it->second)];
  FlatReader r{P, *buf, wrap, &pool, &buf, 0};
  std::size_t pos = r.field(FlatPool::pos_of(t), f.slot);
  if (has) *has = pos != 0;
  return pos ? r.value(oi, FlatPool::pos_of(t), it->second, pos) : r.absent(f);
}

struct FlatModule {
  FlatSchema schema;
};

}  // namespace detail

FlatSchema::FlatSchema() : pool_(std::make_shared<detail::FlatPool>()) {}

FlatSchema& FlatSchema::add(std::string_view text) {
  detail::FlatPool tmp = *pool_;  // all or nothing
  detail::FlatParser ps{text, tmp, 0, 1, {}};
  ps.file();
  *pool_ = std::move(tmp);
  return *this;
}

bool FlatSchema::has(std::string_view type) const {
  if (!type.empty() && type[0] == '.') type.remove_prefix(1);
  return pool_->obj_index.count(std::string(type)) != 0;
}

std::vector<std::string> FlatSchema::types() const {
  std::vector<std::string> out;
  for (const auto& o : pool_->objs) out.push_back(o.name);
  return out;
}

std::string FlatSchema::root_type() const {
  detail::FlatPool& P = *pool_;
  if (P.root.ref.empty()) return "";
  if (detail::flat_resolve(P, P.root) && P.root.obj >= 0) return P.objs[static_cast<std::size_t>(P.root.obj)].name;
  return P.root.ref;
}

std::string FlatSchema::encode(std::string_view type, const Value& value) const {
  detail::FlatPool& P = *pool_;
  int oi = detail::flat_type(P, type);
  bool root = !P.ident.empty() && !P.root.ref.empty() && detail::flat_resolve(P, P.root) && P.root.obj == oi;
  detail::FlatEncoder e{P, {}, {}, 0};
  e.out.append(root ? 8 : 4, '\0');
  if (root) std::memcpy(&e.out[4], P.ident.data(), 4);
  std::size_t t = e.table(oi, value.var(), P.objs[static_cast<std::size_t>(oi)].name);
  e.put_offset(0, t);
  e.pad(e.minalign);
  return std::move(e.out);
}

Value FlatSchema::decode(std::string_view type, std::string_view bytes) const {
  detail::FlatPool& P = *pool_;
  int oi = detail::flat_type(P, type);
  detail::FlatReader r{P, bytes, nullptr, nullptr, nullptr, 0};
  return Value(r.table(oi, r.root()));
}

FlatTable FlatSchema::parse(std::string_view type, std::string bytes) const {
  detail::FlatPool& P = *pool_;
  int oi = detail::flat_type(P, type);
  auto buf = std::make_shared<const std::string>(std::move(bytes));
  detail::FlatReader r{P, *buf, nullptr, nullptr, nullptr, 0};
  std::size_t t = r.root();
  r.field(t, 0);  // the vtable is in the buffer
  return detail::FlatPool::make(pool_, buf, static_cast<std::uint32_t>(t), oi, true);
}

std::string FlatSchema::to_json(std::string_view type, std::string_view bytes) const { return json_encode(decode(type, bytes)); }

std::string FlatSchema::from_json(std::string_view type, std::string_view json_text) const {
  return encode(type, json5_decode(json_text));
}

std::string FlatSchema::identifier(std::string_view bytes) const {
  return bytes.size() >= 8 ? std::string(bytes.substr(4, 4)) : std::string();
}

const std::string& FlatTable::type() const {
  static const std::string none;
  return obj_ < 0 ? none : pool_->objs[static_cast<std::size_t>(obj_)].name;
}

bool FlatTable::has(std::string_view field) const {
  bool h = false;
  detail::flat_get(*this, field, nullptr, &h);
  return h;
}

Value FlatTable::get(std::string_view field) const { return Value(detail::flat_get(*this, field, nullptr, nullptr)); }

std::optional<FlatTable> FlatTable::table(std::string_view field) const {
  if (obj_ < 0) detail::flat_fail("an empty FlatTable");
  detail::FlatPool& P = *pool_;
  const detail::FObject& o = P.objs[static_cast<std::size_t>(obj_)];
  auto it = o.by_name.find(std::string(field));
  if (it == o.by_name.end()) detail::flat_fail(o.name + " has no field " + std::string(field));
  const detail::FField& f = o.fields[static_cast<std::size_t>(it->second)];
  if (f.vec || (f.t.k != detail::FTable && f.t.k != detail::FUnion)) detail::flat_fail(o.name + "." + f.name + " is no table");
  detail::FlatReader r{P, *buf_, nullptr, nullptr, nullptr, 0};
  std::size_t pos = r.field(pos_, f.slot);
  if (!pos) return std::nullopt;
  int mi = f.t.obj;
  if (f.t.k == detail::FUnion) {
    const detail::FField& tf = o.fields[static_cast<std::size_t>(f.type_field)];
    std::size_t tp = r.field(pos_, tf.slot);
    long long m = tp ? r.rd<std::uint8_t>(tp) : 0;
    const detail::FEnum& e = P.enums[static_cast<std::size_t>(f.t.en)];
    std::size_t k = 0;
    while (k < e.vals.size() && e.vals[k] != m) ++k;
    if (k == 0 || k >= e.vals.size()) return std::nullopt;
    detail::FType mt = e.members[k];
    detail::flat_need(P, mt);
    mi = mt.obj;
  }
  detail::flat_ready(P, mi);
  return detail::FlatPool::make(pool_, buf_, static_cast<std::uint32_t>(r.deref(pos)), mi, false);
}

std::vector<std::string> FlatTable::keys() const {
  if (obj_ < 0) return {};
  detail::FlatPool& P = *pool_;
  detail::FlatReader r{P, *buf_, nullptr, nullptr, nullptr, 0};
  std::vector<std::string> out;
  for (const detail::FField& f : P.objs[static_cast<std::size_t>(obj_)].fields)
    if (r.field(pos_, f.slot)) out.push_back(f.name);
  return out;
}

Value FlatTable::value() const {
  if (obj_ < 0) detail::flat_fail("an empty FlatTable");
  detail::FlatReader r{*pool_, *buf_, nullptr, nullptr, nullptr, 0};
  return Value(r.table(obj_, pos_));
}

std::string FlatTable::bytes() const {
  if (obj_ < 0) detail::flat_fail("an empty FlatTable");
  if (root_) return *buf_;
  return schema().encode(type(), value());
}

std::string FlatTable::json() const { return json_encode(value()); }

std::size_t FlatTable::size() const { return buf_ ? buf_->size() : 0; }

FlatSchema FlatTable::schema() const {
  FlatSchema s;
  if (pool_) s.pool_ = pool_;
  return s;
}

Context& Context::enable_flatbuffers(FlatSchema schema) {
  detail::Impl* im = impl();
  if (detail::find_class(im, detail::type_key<detail::FlatModule>())) return *this;
  using detail::FlatModule;
  def_class<FlatTable>("FlatTable")
      .method_fn("get", [im](const FlatTable& t, std::string f) -> Value {  // a table field as another FlatTable
        return Value(detail::flat_get(t, f, im, nullptr));
      })
      .method_fn("has", [](const FlatTable& t, std::string f) { return t.has(f); })
      .method_fn("keys", [](const FlatTable& t) { return t.keys(); })
      .method_fn("value", [](const FlatTable& t) { return t.value(); })
      .method_fn("bytes", [](const FlatTable& t) { return t.bytes(); })
      .method_fn("json", [](const FlatTable& t) { return t.json(); })
      .method_fn("type", [](const FlatTable& t) { return t.type(); })
      .method_fn("size", [](const FlatTable& t) { return static_cast<long long>(t.size()); });
  def_class<FlatModule>("FlatModule")
      .method_fn("add", [](FlatModule& m, std::string text) { m.schema.add(text); })
      .method_fn("has", [](FlatModule& m, std::string type) { return m.schema.has(type); })
      .method_fn("types", [](FlatModule& m) { return m.schema.types(); })
      .method_fn("root_type", [](FlatModule& m) { return m.schema.root_type(); })
      .method_fn("encode", [](FlatModule& m, std::string type, Value v) { return m.schema.encode(type, v); })
      .method_fn("decode", [](FlatModule& m, std::string type, Value b) { return m.schema.decode(type, detail::flat_bytes_arg(b)); })
      .method_fn("parse", [](FlatModule& m, std::string type, Value b) { return m.schema.parse(type, detail::flat_bytes_arg(b)); })
      .method_fn("to_json", [](FlatModule& m, std::string type, Value b) { return m.schema.to_json(type, detail::flat_bytes_arg(b)); })
      .method_fn("from_json", [](FlatModule& m, std::string type, std::string text) { return m.schema.from_json(type, text); })
      .method_fn("identifier", [](FlatModule& m, Value b) { return m.schema.identifier(detail::flat_bytes_arg(b)); });
  detail::find_class(im, detail::type_key<FlatModule>())->module = true;
  auto mod = std::make_shared<FlatModule>();
  mod->schema = std::move(schema);
  im->keep.push_back(mod);
  bind("flatbuffers", *mod);
  return *this;
}

}  // namespace nfcpoly
