// nfceval implementation. See nfceval.hpp and docs/notes/eval.md. Finding the driver, hashing, the cache directory, running the
// driver and dlopen are in nfceval_build.hpp (shared with the tier of lib/ast); the jit route's loading of the JIT and of the IL
// is in nfceval_jit.hpp.
#include "nfceval.hpp"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>

#include "nfceval_build.hpp"
#include "nfceval_jit.hpp"

namespace nfceval {

namespace {

using build::file_exists;
using build::hash_hex;
using build::read_file;
using build::write_file;

bool is_ident(const std::string& s) {
  if (s.empty() || !(std::isalpha((unsigned char)s[0]) || s[0] == '_')) return false;
  for (std::size_t i = 0; i < s.size(); ++i)
    if (!(std::isalnum((unsigned char)s[i]) || s[i] == '_')) return false;
  return true;
}

bool blank(const std::string& s, std::size_t from = 0, std::size_t to = std::string::npos) {
  if (to > s.size()) to = s.size();
  for (std::size_t i = from; i < to; ++i)
    if (!std::isspace((unsigned char)s[i])) return false;
  return true;
}

// What the snippet looks like: does it contain a `return` token, and where does the last top-level
// ';' end the final statement (npos: none). Strings, characters and comments are skipped.
struct Scan {
  bool has_return = false;
  std::size_t last_semi = std::string::npos;
};

Scan scan(const std::string& s) {
  Scan r;
  int depth = 0;
  for (std::size_t i = 0; i < s.size();) {
    char c = s[i];
    if (c == '/' && i + 1 < s.size() && s[i + 1] == '/') {
      while (i < s.size() && s[i] != '\n') ++i;
    } else if (c == '/' && i + 1 < s.size() && s[i + 1] == '*') {
      i += 2;
      while (i + 1 < s.size() && !(s[i] == '*' && s[i + 1] == '/')) ++i;
      i += 2;
    } else if (c == '"' || c == '\'') {
      ++i;
      while (i < s.size() && s[i] != c) i += (s[i] == '\\') ? 2 : 1;
      ++i;
    } else if (std::isalpha((unsigned char)c) || c == '_') {
      std::size_t b = i;
      while (i < s.size() && (std::isalnum((unsigned char)s[i]) || s[i] == '_')) ++i;
      if (s.compare(b, i - b, "return") == 0) r.has_return = true;
    } else {
      if (c == '(' || c == '[' || c == '{') ++depth;
      else if (c == ')' || c == ']' || c == '}') --depth;
      else if (c == ';' && depth == 0) r.last_semi = i;
      ++i;
    }
  }
  return r;
}

// The snippet as a function body. Line numbers are preserved (no newline is added before the end).
std::string wrap_body(const std::string& code, bool is_void) {
  Scan sc = scan(code);
  if (sc.has_return) return code;
  std::size_t from = sc.last_semi == std::string::npos ? 0 : sc.last_semi + 1;
  if (blank(code, from)) return code;  // ends with ';' (or is empty)
  // a trailing block statement ("if (c) { ... }") is not an expression
  std::size_t e = code.find_last_not_of(" \t\r\n");
  std::size_t b = code.find_first_not_of(" \t\r\n", from);
  if (code[e] == '}') return code;
  static const char* const kw[] = {"if", "for", "while", "switch", "do", "try", "{"};
  for (const char* k : kw) {
    std::size_t n = std::strlen(k);
    if (code.compare(b, n, k) == 0 && (n == 1 || b + n >= code.size() || !(std::isalnum((unsigned char)code[b + n]) || code[b + n] == '_')))
      return code;
  }
  if (is_void) return code + ";";
  return code.substr(0, from) + " return (" + code.substr(from) + "\n);";
}

bool unspellable(const std::string& t) {
  return t.empty() || t.find("lambda") != std::string::npos || t.find("<unnamed") != std::string::npos ||
         t.find("anonymous") != std::string::npos || t.find('{') != std::string::npos ||
         t.find("<unknown") != std::string::npos;
}

struct Loaded {
  void* handle = nullptr;      // the shared object (null on the jit route)
  jit::Unit unit;              // the jit route: the snippet's code
  int (*entry)(void* const*, void*, char*, unsigned long) = nullptr;
  unsigned long used = 0;      // the engine's eval count at its last eval (least recently used: the smallest)
  unsigned active = 0;         // evals of it running (re-entrant ones): not forgotten while running
  bool kept = false;           // the JIT would not release it (jit::release): it stays, and set_max_loaded does not count it
};

Engine::Route route_from_env() {
  const char* e = std::getenv("NFCEVAL_JIT");
  // ("qbemir": the name from before 2026-12-25)
  return e && (std::strcmp(e, "pathb") == 0 || std::strcmp(e, "qbemir") == 0) ? Engine::Route::jit : Engine::Route::shared_object;
}

// NFCEVAL_JIT_ADAPT: 1 (the defaults), PERIOD or PERIOD,SIZE; 0 or nothing: off.
void adapt_from_env(unsigned* period, unsigned* size) {
  const char* e = std::getenv("NFCEVAL_JIT_ADAPT");
  if (!e || !*e) return;
  char* end = nullptr;
  unsigned long p = std::strtoul(e, &end, 10);
  if (end == e) return;
  *period = p == 1 ? 1000 : static_cast<unsigned>(p);
  *size = 64;
  if (*end == ',') *size = static_cast<unsigned>(std::strtoul(end + 1, nullptr, 10));
}

}  // namespace

struct Engine::Impl {
#ifdef NFCEVAL_DEFAULT_DRIVER
  std::string driver = build::default_driver(__FILE__, NFCEVAL_DEFAULT_DRIVER);
#else
  std::string driver = build::default_driver(__FILE__);
#endif
  std::string cache;
  std::vector<std::string> flags;
  unsigned timeout = 300;
  std::string prelude;
  std::vector<detail::Slot> slots;
  std::map<std::string, Loaded> loaded;  // key -> its code
  unsigned compiles = 0, loads = 0;
  unsigned long evals = 0;
  unsigned max_loaded = 0, forgotten = 0;
  std::size_t gone_cached = 0, gone_compiled = 0, gone_tiered = 0;  // jit_cached/jit_compiled/jit_tiered of the snippets forgotten
  Route route = route_from_env();
  unsigned adapt_period = 0, adapt_size = 0;  // the jit route's adaptive mode (set_jit_adapt); period 0: off
  Impl() { adapt_from_env(&adapt_period, &adapt_size); }
  bool adaptive() const { return route == Route::jit && adapt_period; }
  // The key of each snippet evaluated since the configuration last changed, by its result type and text: a further eval of a loaded snippet
  // then neither writes its source nor hashes it, which was all but a twentieth of its cost (60 thousand instructions).
  std::map<std::string, std::string> memo;
  std::string memo_backend;  // NFCXX_BACKEND when the keys were made (it is part of a shared object's key)

  // What the source or the key is made of has changed.
  void changed() { memo.clear(); }

  static std::string memo_name(const std::string& code, const std::string& r_type) {
    std::string m;
    m.reserve(r_type.size() + 1 + code.size());
    m += r_type;
    m += '\0';
    m += code;
    return m;
  }

  // The loaded snippet of NAME (memo_name), or null: not evaluated under this configuration, or forgotten since.
  Loaded* recall(const std::string& name) {
    if (memo.empty()) return nullptr;
    if (route != Route::jit) {
      const char* be = std::getenv("NFCXX_BACKEND");
      if (memo_backend != (be ? be : "")) {
        memo.clear();
        return nullptr;
      }
    }
    auto m = memo.find(name);
    if (m == memo.end()) return nullptr;
    auto it = loaded.find(m->second);
    return it == loaded.end() ? nullptr : &it->second;
  }

  void remember(const std::string& name, const std::string& key) {
    if (memo.size() >= 4096) memo.clear();  // (a host that evaluates ever new texts)
    if (memo.empty()) {
      const char* be = std::getenv("NFCXX_BACKEND");
      memo_backend = be ? be : "";
    }
    memo[name] = key;
  }
  std::string jit_lib;  // "": jit::default_lib
  const jit::Api* api = nullptr;

  std::string cache_dir() {
    if (cache.empty()) cache = build::default_cache_dir("NFCEVAL_CACHE", "nfceval-cache");
    return cache;
  }

  void ensure_cache() {
    std::string err = build::ensure_cache_dir(cache_dir());
    if (!err.empty()) throw Error("nfceval: " + err);
  }

  // Runs the driver: SRC (written to BASE.cpp) to OUT, through a temporary file installed by rename. EXTRA: arguments before the
  // source; ENV: settings for the driver's environment. Throws CompileError (or Error when the driver cannot be run).
  void compile_to(const std::string& base, const std::string& src, const std::string& out, const char* const* extra,
                  const std::vector<std::string>* env) {
    std::string pid = std::to_string((long)::getpid());
    std::size_t dot = out.rfind('.');
    std::string cpp = base + ".cpp", tmp = base + "." + pid + out.substr(dot), log = base + "." + pid + ".log";
    if (!write_file(cpp, src)) throw Error("nfceval: cannot write " + cpp);
    std::vector<std::string> args;
    args.push_back(driver);
    for (const char* const* e = extra; *e; ++e) args.push_back(*e);
    for (const std::string& f : flags) args.push_back(f);
    args.push_back(cpp);
    args.push_back("-o");
    args.push_back(tmp);
    int status = 0;
    ++compiles;
    std::string text = build::run_driver(args, log, timeout, status, env);
    ::unlink(log.c_str());
    if (status != 0 || !file_exists(tmp)) {
      ::unlink(tmp.c_str());
      std::string why = build::failure_reason(status, driver, timeout);
      if (status == 127 || status == -2) throw Error("nfceval: " + why + "\n" + text);
      throw CompileError("nfceval: " + why + "\n" + text);
    }
    if (::rename(tmp.c_str(), out.c_str()) != 0) {
      ::unlink(tmp.c_str());
      throw Error("nfceval: cannot install " + out + ": " + std::strerror(errno));
    }
  }

  // The jit route: the IL (cached as BASE.ssa; the driver runs only when it is not there), compiled in this process, with the code
  // cached in <cache>/jit.
  Loaded& load_jit(const std::string& key, const std::string& src, const std::string& base) {
    std::string ssa = base + ".ssa";
    if (!file_exists(ssa)) {
      static const char* const extra[] = {"-c", nullptr};
      std::vector<std::string> env;
      env.push_back("NFCXX_BACKEND=pathb");  // the IL is Path B's
      env.push_back("NFCXX_PATHB_IL=1");     // scripts/pathb-cc.rb: the output is the IL, not an object
      compile_to(base, src, ssa, extra, &env);
    }
    std::string il = read_file(ssa);
    // An object instead of IL: the driver fell back to another backend (Path B refused the unit), or does not know NFCXX_PATHB_IL
    if (il.empty() || il.compare(0, 4, "\x7f" "ELF") == 0) {
      ::unlink(ssa.c_str());
      throw Error("nfceval: the driver wrote no IL for " + base + ".cpp (Path B refused the unit, or the driver has no "
                  "NFCXX_PATHB_IL); use the shared_object route");
    }
    std::string err;
    if (!api) {
      jit::Locked l;
#ifdef NFCEVAL_JIT_DEFAULT_LIB
      std::string lib = jit_lib.empty() ? jit::default_lib(__FILE__, NFCEVAL_JIT_DEFAULT_LIB) : jit_lib;
#else
      std::string lib = jit_lib.empty() ? jit::default_lib(__FILE__) : jit_lib;
#endif
      api = jit::api(lib, &err);
      if (!api) throw Error("nfceval: " + err);
    }
    std::string code = cache_dir() + "/jit";
    err = build::ensure_cache_dir(code);
    if (!err.empty()) throw Error("nfceval: " + err);
    jit::Unit u;
    if (!jit::load(*api, il, ssa, code, "nfceval_entry", &u, &err, adapt_period, static_cast<int>(adapt_size))) throw Error("nfceval: " + err);
    ++loads;
    Loaded& l = loaded[key];
    l.unit = u;
    *reinterpret_cast<void**>(&l.entry) = u.entry;
    return l;
  }

  Loaded& load(const std::string& key, const std::string& src) {
    auto it = loaded.find(key);
    if (it != loaded.end()) return it->second;
    ensure_cache();
    if (route == Route::jit) return load_jit(key, src, cache_dir() + "/nfceval-" + key);
    std::string base = cache_dir() + "/nfceval-" + key;
    std::string so = base + ".so";
    if (!file_exists(so)) {
#ifdef __APPLE__
      // what the snippet takes from the host is found when it is loaded: ld refuses it otherwise
      static const char* const extra[] = {"-shared", "-Wl,-undefined,dynamic_lookup", nullptr};
#else
      static const char* const extra[] = {"-shared", nullptr};
#endif
      compile_to(base, src, so, extra, nullptr);
    }
    void* sym = nullptr;
    std::string err;
    void* h = build::open_so(so, "nfceval_entry", &sym, &err);
    if (!h) throw Error("nfceval: " + err);
    ++loads;
    Loaded& l = loaded[key];
    l.handle = h;
    *reinterpret_cast<void**>(&l.entry) = sym;
    return l;
  }

  // Unloads the snippet under KEY (Engine::forget): false when it is not loaded, is running, or the JIT keeps it.
  bool forget(const std::string& key) {
    auto it = loaded.find(key);
    if (it == loaded.end() || it->second.active || it->second.kept) return false;
    Loaded& l = it->second;
    if (l.handle) {
      ::dlclose(l.handle);  // its .fini_array and __cxa_atexit handlers run
    } else {
      std::size_t c = l.unit.from_cache, m = l.unit.compiled, t = jit::tiered(*api, l.unit);
      std::string err;
      if (!jit::release(*api, &l.unit, &err)) {
        l.kept = true;
        return false;
      }
      gone_cached += c;
      gone_compiled += m;
      gone_tiered += t;
    }
    loaded.erase(it);
    ++forgotten;
    return true;
  }

  // set_max_loaded: forgets the least recently used snippets beyond the limit (not the running ones, nor those the JIT keeps).
  void trim() {
    if (!max_loaded) return;
    for (;;) {
      std::size_t n = 0;
      auto lru = loaded.end();
      for (auto it = loaded.begin(); it != loaded.end(); ++it) {
        if (it->second.kept) continue;
        ++n;
        if (!it->second.active && (lru == loaded.end() || it->second.used < lru->second.used)) lru = it;
      }
      if (n <= max_loaded || lru == loaded.end()) return;
      std::string key = lru->first;
      forget(key);  // a kept one is not counted again
    }
  }

  std::string cache_key(const std::string& src) const {
    std::string k = src;
    k += "\n//driver:" + driver;
    for (const std::string& f : flags) k += "\n//flag:" + f;
    if (route == Route::jit) {
      k += "\n//route:jit";  // the IL (always Path B's); the code cache has a key of its own (the IL, the JIT's build)
    } else {
      const char* be = std::getenv("NFCXX_BACKEND");
      k += std::string("\n//backend:") + (be ? be : "");
    }
    return hash_hex(k);
  }
};

Engine::Engine() : p_(new Impl) {}

Engine::~Engine() {
  for (auto& kv : p_->loaded)
    if (kv.second.handle) ::dlclose(kv.second.handle);
}

Engine& Engine::set_route(Route r) {
  p_->changed();
  p_->route = r;
  return *this;
}
Engine::Route Engine::route() const { return p_->route; }
Engine& Engine::set_jit_lib(std::string path) {
  p_->jit_lib = std::move(path);
  return *this;
}

Engine& Engine::set_jit_adapt(unsigned period, unsigned size) {
  p_->changed();
  p_->adapt_period = period;
  p_->adapt_size = size;
  return *this;
}

Engine& Engine::set_driver(std::string path) {
  p_->changed();
  p_->driver = std::move(path);
  return *this;
}
Engine& Engine::set_cache_dir(std::string dir) {
  p_->cache = std::move(dir);
  return *this;
}
Engine& Engine::add_flag(std::string flag) {
  p_->changed();
  p_->flags.push_back(std::move(flag));
  return *this;
}
Engine& Engine::set_compile_timeout(unsigned seconds) {
  p_->timeout = seconds;
  return *this;
}
Engine& Engine::prelude(const std::string& code) {
  p_->changed();
  p_->prelude += code;
  p_->prelude += "\n";
  return *this;
}
Engine& Engine::include(const std::string& header) {
  if (!header.empty() && header[0] == '<') return prelude("#include " + header);
  return prelude("#include \"" + header + "\"");
}

static detail::Slot* find_slot(std::vector<detail::Slot>& v, const std::string& name) {
  for (detail::Slot& s : v)
    if (s.name == name) return &s;
  return nullptr;
}

// False when the binding only has another object or function of the same declaration: the sources stay what they were.
static bool put_slot(std::vector<detail::Slot>& v, detail::Slot s) {
  detail::Slot* old = find_slot(v, s.name);
  if (!old) {
    v.push_back(std::move(s));
    return true;
  }
  bool differs = old->decl != s.decl || old->words.size() != s.words.size();
  *old = std::move(s);
  return differs;
}

Engine& Engine::bind_ref(const std::string& name, const std::string& type, void* addr) {
  if (!is_ident(name)) throw Error("nfceval: '" + name + "' is not an identifier");
  if (unspellable(type))
    throw Error("nfceval: cannot spell the type of '" + name + "' (" + type + "); pass it as the third argument of bind()");
  detail::Slot s;
  s.name = name;
  s.decl = "typedef " + type + " nfceval_T_" + name + "; [[maybe_unused]] nfceval_T_" + name + "& " + name + " = *static_cast<nfceval_T_" + name +
           "*>(nfceval_t[@0]);";
  s.words.push_back(addr);
  if (put_slot(p_->slots, std::move(s))) p_->changed();
  return *this;
}

Engine& Engine::bind_function(const std::string& name, const std::string& ret, const std::vector<std::string>& args,
                              void* thunk, void* state, std::unique_ptr<void, void (*)(void*)> keep) {
  if (!is_ident(name)) throw Error("nfceval: '" + name + "' is not an identifier");
  if (unspellable(ret)) throw Error("nfceval: cannot spell the return type of '" + name + "'");
  std::string params, call, ptrty = ret + " (*)(void*";
  for (std::size_t i = 0; i < args.size(); ++i) {
    if (unspellable(args[i])) throw Error("nfceval: cannot spell parameter " + std::to_string(i) + " of '" + name + "'");
    std::string n = "a" + std::to_string(i);
    params += (i ? ", " : "") + args[i] + " " + n;
    call += ", nfceval_fwd<" + args[i] + ">(" + n + ")";
    ptrty += ", " + args[i];
  }
  ptrty += ")";
  detail::Slot s;
  s.name = name;
  // fn: file-scope function (placed before the snippet function); @0/@1 are the table indices.
  s.decl = "@F [[maybe_unused]] static " + ret + " " + name + "(" + params + ") { return reinterpret_cast<" + ptrty + ">(nfceval_tbl_[@0])(nfceval_tbl_[@1]" +
           call + "); }";
  s.words.push_back(thunk);
  s.words.push_back(state);
  s.keep = std::move(keep);
  if (put_slot(p_->slots, std::move(s))) p_->changed();
  return *this;
}

Engine& Engine::unbind(const std::string& name) {
  for (std::size_t i = 0; i < p_->slots.size(); ++i)
    if (p_->slots[i].name == name) {
      p_->changed();
      p_->slots.erase(p_->slots.begin() + i);
      break;
    }
  return *this;
}

static void replace_all(std::string& s, const std::string& from, const std::string& to) {
  for (std::size_t p = 0; (p = s.find(from, p)) != std::string::npos; p += to.size()) s.replace(p, from.size(), to);
}

std::string Engine::generate(const std::string& code, const std::string& r_type) const {
  bool is_void = r_type.empty();
  std::string fns, refs;
  std::size_t idx = 0;
  for (const detail::Slot& s : p_->slots) {
    std::string d = s.decl;
    bool is_fn = d.compare(0, 3, "@F ") == 0;
    if (is_fn) d = d.substr(3);
    replace_all(d, "@0", std::to_string(idx));
    replace_all(d, "@1", std::to_string(idx + 1));
    idx += s.words.size();
    (is_fn ? fns : refs) += d + "\n";
  }
  std::string o;
  o += "// generated by nfceval\n";
  o += "#include <new>\n#include <exception>\n#include <stdexcept>\n#include <string>\n#include <cstdio>\n"
       "#include <cstdlib>\n#include <cstring>\n#include <cmath>\n#include <type_traits>\n";
  o += p_->prelude;
  o += "static void* const* nfceval_tbl_;\n"
       "template <class T> T&& nfceval_fwd(typename std::remove_reference<T>::type& t) { return static_cast<T&&>(t); }\n";
  o += fns;
  if (!is_void) o += "typedef " + r_type + " nfceval_R;\n";
  // Adaptive: the body stays a function of its own. Inside nfceval_entry all of it is under the `try`, and the library inlines nothing at a
  // call that a landing pad follows.
  if (p_->adaptive()) o += "__attribute__((noinline)) ";
  o += is_void ? "static void nfceval_body(void* const* nfceval_t) {\n" : "static nfceval_R nfceval_body(void* const* nfceval_t) {\n";
  o += refs;
  o += "#line 1 \"snippet\"\n";
  o += wrap_body(code, is_void);
  o += "\n#line 1 \"nfceval-generated\"\n";
  // not reached when the snippet returns; the condition keeps the compiler from warning about unreachable code
  if (!is_void) o += "  if (nfceval_tbl_) throw std::runtime_error(\"snippet did not return a value\");\n  __builtin_unreachable();\n";
  o += "}\n";
  o += "static void nfceval_msg(char* d, unsigned long n, const char* m) {\n"
       "  if (n == 0) return;\n  std::strncpy(d, m, n - 1);\n  d[n - 1] = 0;\n}\n";
  o += "extern \"C\" int nfceval_entry(void* const* t, void* res, char* err, unsigned long errn) {\n"
       "  nfceval_tbl_ = t;\n  (void)res;\n  try {\n";
  o += is_void ? "    nfceval_body(t);\n" : "    ::new (res) nfceval_R(nfceval_body(t));\n";
  o += "    return 0;\n"
       "  } catch (const std::exception& e) {\n    nfceval_msg(err, errn, e.what());\n    return 1;\n"
       "  } catch (...) {\n    nfceval_msg(err, errn, \"unknown exception\");\n    return 1;\n  }\n}\n";
  return o;
}

void Engine::run(const std::string& code, const std::string& r_type, void* result) {
  std::string name = Impl::memo_name(code, r_type);
  Loaded* found = p_->recall(name);
  if (!found) {
    std::string src = generate(code, r_type), key = p_->cache_key(src);
    found = &p_->load(key, src);
    p_->remember(name, key);
  }
  Loaded& l = *found;  // (a map node: stays in place while it is running, as forget skips it)
  l.used = ++p_->evals;
  std::vector<void*> table;
  table.reserve(2 * p_->slots.size() + 1);
  for (const detail::Slot& s : p_->slots)
    for (void* w : s.words) table.push_back(w);
  table.push_back(nullptr);
  char err[2048];
  err[0] = 0;
  ++l.active;
  int rc = l.entry(table.data(), result, err, sizeof err);
  --l.active;
  p_->trim();
  if (rc != 0) throw RuntimeError(err);
}

bool Engine::forget_source(const std::string& src) { return p_->forget(p_->cache_key(src)); }

Engine& Engine::set_max_loaded(unsigned n) {
  p_->max_loaded = n;
  p_->trim();
  return *this;
}
unsigned Engine::loaded() const { return static_cast<unsigned>(p_->loaded.size()); }
unsigned Engine::forgotten() const { return p_->forgotten; }

unsigned Engine::compiles() const { return p_->compiles; }
unsigned Engine::loads() const { return p_->loads; }
unsigned long Engine::jit_cached() const {
  unsigned long n = p_->gone_cached;
  for (const auto& kv : p_->loaded) n += kv.second.unit.from_cache;
  return n;
}
unsigned long Engine::jit_compiled() const {
  unsigned long n = p_->gone_compiled;
  for (const auto& kv : p_->loaded) n += kv.second.unit.compiled;
  return n;
}
unsigned long Engine::jit_tiered() const {
  unsigned long n = p_->gone_tiered;
  for (const auto& kv : p_->loaded)
    if (kv.second.unit.adapt) n += jit::tiered(*p_->api, kv.second.unit);
  return n;
}
const std::string& Engine::cache_dir() const {
  static thread_local std::string s;
  s = p_->cache_dir();
  return s;
}

}  // namespace nfceval
