// nfcast-cmake: the built-in commands (the flow-control ones are in nfcast_cmake_vm.cpp, execute_process in
// nfcast_cmake_proc.cpp).
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <functional>
#include <filesystem>
#include <set>
#include <sstream>
#include <stdexcept>

#include "../../poly/nfcpoly.hpp"  // string(JSON): nfcpoly::Json, the document reader
#include "nfcast_cmake_impl.hpp"

#if defined(__unix__) || defined(__APPLE__)
#include <dirent.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <fnmatch.h>
#include <sys/types.h>
#include <sys/utsname.h>
#include <unistd.h>
#endif

namespace nfcast {
namespace cmake {

std::string lower(std::string s) {
  for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}
std::string upper(std::string s) {
  for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  return s;
}

bool is_off(std::string_view v) {
  std::string u = upper(std::string(v));
  if (u.empty() || u == "0" || u == "OFF" || u == "NO" || u == "FALSE" || u == "N" || u == "IGNORE" || u == "NOTFOUND") return true;
  return u.size() >= 9 && u.compare(u.size() - 9, 9, "-NOTFOUND") == 0;
}

std::optional<double> number(const std::string& s) {
  if (s.empty()) return std::nullopt;
  const char* b = s.c_str();
  char* e = nullptr;
  double d;
  if (s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) d = static_cast<double>(std::strtoll(b, &e, 16));
  else d = std::strtod(b, &e);
  if (e == b || *e) return std::nullopt;
  return d;
}

namespace {

using Args = std::vector<std::string>;

[[noreturn]] void err(const std::string& m) { throw CmdError{m}; }

std::string join(const Args& a, std::size_t from = 0, std::size_t to = std::string::npos, const char* sep = ";") {
  std::string out;
  if (to > a.size()) to = a.size();
  for (std::size_t k = from; k < to; ++k) {
    if (k > from) out += sep;
    out += a[k];
  }
  return out;
}

void need(const Args& a, std::size_t n, const char* what) {
  if (a.size() < n) err(std::string(what) + " called with incorrect number of arguments");
}

std::vector<std::string> list_of(Impl& I, Task& t, const std::string& var) {
  std::optional<std::string> v = I.var(t, var);
  return v ? State::split_list(*v, true) : std::vector<std::string>();
}

Regex make_regex(const std::string& re) {
  Regex r;
  if (!r.compile(re)) err("Regular expression \"" + re + "\" cannot compile");
  return r;
}

void set_matches(Impl& I, Task& t, const std::string& in, const Regex::Match* m) {
  for (int k = 0; k < Regex::max_groups; ++k) {
    std::string n = "CMAKE_MATCH_" + std::to_string(k);
    if (m && m->matched(k)) I.set_var(t, n, m->str(in, k));
    else if (I.var(t, n)) I.unset_var(t, n);
  }
  I.set_var(t, "CMAKE_MATCH_COUNT", m ? std::to_string(m->groups - 1) : "0");
}

std::string cur_source(Impl& I, Task& t) {
  std::optional<std::string> v = I.var(t, "CMAKE_CURRENT_SOURCE_DIR");
  return v ? *v : I.dir_of(t)->source;
}

bool read_text(Impl& I, const std::string& path, std::string& out) {
  if (I.st->read_file) return I.st->read_file(path, out);
  std::ifstream f(path, std::ios::binary);
  if (!f.good()) return false;
  std::ostringstream ss;
  ss << f.rdbuf();
  out = ss.str();
  return true;
}

// ---- variables ----------------------------------------------------------------------------------------------------
void b_set(Impl& I, Task& t, const Cmd&, Args& a) {
  need(a, 1, "set");
  const std::string& n = a[0];
  if (n.compare(0, 4, "ENV{") == 0 && n.back() == '}') {
    std::string e = n.substr(4, n.size() - 5);
#if defined(__unix__) || defined(__APPLE__)
    if (a.size() > 1 && !a[1].empty()) setenv(e.c_str(), a[1].c_str(), 1);
    else unsetenv(e.c_str());
#endif
    return;
  }
  bool force = a.back() == "FORCE";
  std::size_t ci = a.size() >= 4 ? a.size() - (force ? 4 : 3) : std::string::npos;
  if (ci != std::string::npos && ci >= 1 && a[ci] == "CACHE") {
    std::string type = a[ci + 1], doc = a[ci + 2];
    std::string value = join(a, 1, ci);
    auto it = I.cache.find(n);
    if (it == I.cache.end() || force || type == "INTERNAL") {
      CacheEntry& e = I.cache[n];
      e.value = value;
      e.type = type;
      e.doc = doc;
    } else if (it->second.type == "UNINITIALIZED") {
      // a -D value without a type: a relative path is taken from where cmake runs
      if ((type == "PATH" || type == "FILEPATH") && !it->second.value.empty() && it->second.value[0] != '/' &&
          it->second.value.find(';') == std::string::npos) {
        std::error_code ec;
        const std::string cwd = std::filesystem::current_path(ec).string();
        if (!ec && std::filesystem::exists(it->second.value, ec)) it->second.value = I.abs_path(cwd, it->second.value);
      }
      it->second.type = type;
      it->second.doc = doc;
    }
    // as cmake: the cache entry shows through, so a normal variable of the same name in this scope is removed
    I.unset_var(t, n);
    return;
  }
  bool parent = a.size() >= 2 && a.back() == "PARENT_SCOPE";
  std::size_t end = a.size() - (parent ? 1 : 0);
  if (end <= 1) {
    if (parent) I.set_parent(t, n, std::nullopt);
    else I.unset_var(t, n);
    return;
  }
  std::string v = join(a, 1, end);
  if (parent) I.set_parent(t, n, v);
  else I.set_var(t, n, v);
}

void b_unset(Impl& I, Task& t, const Cmd&, Args& a) {
  need(a, 1, "unset");
  const std::string& n = a[0];
  if (n.compare(0, 4, "ENV{") == 0 && n.back() == '}') {
#if defined(__unix__) || defined(__APPLE__)
    unsetenv(n.substr(4, n.size() - 5).c_str());
#endif
    return;
  }
  if (a.size() == 2 && a[1] == "CACHE") I.cache.erase(n);
  else if (a.size() == 2 && a[1] == "PARENT_SCOPE") I.set_parent(t, n, std::nullopt);
  else if (a.size() == 1) I.unset_var(t, n);
  else err("unset called with an invalid option");
}

void b_option(Impl& I, Task& t, const Cmd&, Args& a) {
  need(a, 2, "option");
  if (I.cache.count(a[0])) return;
  // CMP0077: a normal variable of that name wins
  const Slot* s = I.scope_of(t)->find(a[0]);
  if (s && s->kind != Slot::Unset) return;
  CacheEntry& e = I.cache[a[0]];
  e.value = a.size() > 2 ? a[2] : "OFF";
  e.type = "BOOL";
  e.doc = a[1];
}

void b_mark_as_advanced(Impl& I, Task&, const Cmd&, Args& a) {
  bool clear = !a.empty() && a[0] == "CLEAR";
  std::size_t k = !a.empty() && (a[0] == "CLEAR" || a[0] == "FORCE") ? 1 : 0;
  for (; k < a.size(); ++k) {
    auto it = I.cache.find(a[k]);
    if (it != I.cache.end()) it->second.props["ADVANCED"] = clear ? "0" : "1";
  }
}

// ---- message ------------------------------------------------------------------------------------------------------
void b_message(Impl& I, Task& t, const Cmd& c, Args& a) {
  if (a.empty()) err("called with incorrect number of arguments");
  MessageLevel lv = MessageLevel::Notice;
  std::size_t k = 0;
  if (!a.empty()) {
    static const std::pair<const char*, MessageLevel> modes[] = {
        {"NOTICE", MessageLevel::Notice},       {"STATUS", MessageLevel::Status},
        {"VERBOSE", MessageLevel::Verbose},     {"DEBUG", MessageLevel::Debug},
        {"TRACE", MessageLevel::Trace},         {"WARNING", MessageLevel::Warning},
        {"AUTHOR_WARNING", MessageLevel::AuthorWarning}, {"DEPRECATION", MessageLevel::Deprecation},
        {"SEND_ERROR", MessageLevel::SendError}, {"FATAL_ERROR", MessageLevel::FatalError},
        {"CHECK_START", MessageLevel::CheckStart}, {"CHECK_PASS", MessageLevel::CheckPass},
        {"CHECK_FAIL", MessageLevel::CheckFail}};
    for (auto& m : modes)
      if (a[0] == m.first) {
        lv = m.second;
        k = 1;
      }
    if (a[0] == "CONFIGURE_LOG") return;
  }
  std::string text = join(a, k, std::string::npos, "");
  if (lv == MessageLevel::CheckStart) {
    I.st->impl();
    std::optional<std::string> stack = I.var(t, "__nfcast_cmake_checks");
    I.set_var(t, "__nfcast_cmake_checks", stack && !stack->empty() ? *stack + ";" + text : text);
  } else if (lv == MessageLevel::CheckPass || lv == MessageLevel::CheckFail) {
    std::vector<std::string> st = list_of(I, t, "__nfcast_cmake_checks");
    std::string what = st.empty() ? std::string() : st.back();
    if (!st.empty()) st.pop_back();
    I.set_var(t, "__nfcast_cmake_checks", join(st));
    text = what + " - " + text;
  }
  if (lv == MessageLevel::FatalError) err(text);
  I.emit(lv, &t, c.orig, text);
  if (lv == MessageLevel::SendError && !t.send_error) {
    t.send_error = true;
    t.error = I.where(t) + ": " + text;
  }
}

// ---- math -------------------------------------------------------------------------------------------------------------
struct MathParser {
  const std::string& s;
  std::size_t p = 0;
  void ws() {
    while (p < s.size() && std::isspace(static_cast<unsigned char>(s[p]))) ++p;
  }
  [[noreturn]] void bad() { err("math cannot parse the expression: \"" + s + "\": syntax error, unexpected token."); }
  long long primary() {
    ws();
    if (p >= s.size()) bad();
    char c = s[p];
    if (c == '(') {
      ++p;
      long long v = expr_or();
      ws();
      if (p >= s.size() || s[p] != ')') bad();
      ++p;
      return v;
    }
    if (c == '-') {
      ++p;
      return -primary();
    }
    if (c == '+') {
      ++p;
      return primary();
    }
    if (c == '~') {
      ++p;
      return ~primary();
    }
    if (!std::isdigit(static_cast<unsigned char>(c))) bad();
    const char* b = s.c_str() + p;
    char* e = nullptr;
    errno = 0;
    long long v = (s.compare(p, 2, "0x") == 0 || s.compare(p, 2, "0X") == 0) ? static_cast<long long>(std::strtoull(b, &e, 16))
                                                                             : std::strtoll(b, &e, 10);
    p += static_cast<std::size_t>(e - b);
    return v;
  }
  long long mul() {
    long long v = primary();
    for (;;) {
      ws();
      if (p >= s.size()) return v;
      char c = s[p];
      if (c != '*' && c != '/' && c != '%') return v;
      ++p;
      long long r = primary();
      if ((c == '/' || c == '%') && r == 0) err("math cannot evaluate the expression: \"" + s + "\": divide by zero.");
      v = c == '*' ? v * r : c == '/' ? v / r : v % r;
    }
  }
  long long add() {
    long long v = mul();
    for (;;) {
      ws();
      if (p >= s.size() || (s[p] != '+' && s[p] != '-')) return v;
      char c = s[p++];
      long long r = mul();
      v = c == '+' ? v + r : v - r;
    }
  }
  long long shift() {
    long long v = add();
    for (;;) {
      ws();
      if (s.compare(p, 2, "<<") == 0) {
        p += 2;
        v = static_cast<long long>(static_cast<unsigned long long>(v) << add());
      } else if (s.compare(p, 2, ">>") == 0) {
        p += 2;
        v = v >> add();
      } else return v;
    }
  }
  long long expr_and() {
    long long v = shift();
    for (;;) {
      ws();
      if (p < s.size() && s[p] == '&') {
        ++p;
        v &= shift();
      } else return v;
    }
  }
  long long expr_xor() {
    long long v = expr_and();
    for (;;) {
      ws();
      if (p < s.size() && s[p] == '^') {
        ++p;
        v ^= expr_and();
      } else return v;
    }
  }
  long long expr_or() {
    long long v = expr_xor();
    for (;;) {
      ws();
      if (p < s.size() && s[p] == '|') {
        ++p;
        v |= expr_xor();
      } else return v;
    }
  }
};

void b_math(Impl& I, Task& t, const Cmd&, Args& a) {
  if (a.size() < 3 || a[0] != "EXPR") err("math sub-command EXPR requires an output variable and an expression");
  MathParser mp{a[2]};
  long long v = mp.expr_or();
  mp.ws();
  if (mp.p != a[2].size()) mp.bad();
  bool hex = a.size() >= 5 && a[3] == "OUTPUT_FORMAT" && a[4] == "HEXADECIMAL";
  if (a.size() >= 5 && a[3] == "OUTPUT_FORMAT" && a[4] != "HEXADECIMAL" && a[4] != "DECIMAL")
    err("math sub-command EXPR given unknown OUTPUT_FORMAT \"" + a[4] + "\"");
  char buf[64];
  if (hex) std::snprintf(buf, sizeof buf, "0x%llx", static_cast<unsigned long long>(v));
  else std::snprintf(buf, sizeof buf, "%lld", v);
  I.set_var(t, a[1], buf);
}

// ---- string -----------------------------------------------------------------------------------------------------------
std::string regex_replace_cmake(const std::string& in, const Regex& re, const std::string& repl) {
  std::string out;
  std::size_t b = 0;
  Regex::Match m;
  while (re.search(in, m, b)) {
    out.append(in, b, m.begin() - b);
    for (std::size_t k = 0; k < repl.size(); ++k) {
      if (repl[k] == '\\' && k + 1 < repl.size()) {
        char d = repl[k + 1];
        if (std::isdigit(static_cast<unsigned char>(d))) {
          std::size_t g = static_cast<std::size_t>(d - '0');
          if (g < Regex::max_groups) out += m.str(in, static_cast<int>(g));
          ++k;
          continue;
        }
        if (d == 'n') out += '\n';
        else if (d == 't') out += '\t';
        else out += d;
        ++k;
        continue;
      }
      out += repl[k];
    }
    if (m.end() == m.begin()) {
      if (m.end() == in.size()) {
        b = in.size();
        break;
      }
      out += in[m.end()];
      b = m.end() + 1;
    } else {
      b = m.end();
    }
  }
  out.append(in, b, std::string::npos);
  return out;
}

std::string configure(Impl& I, Task& t, const std::string& in, bool at_only, bool escape_quotes) {
  std::string out;
  std::size_t p = 0;
  auto val = [&](const std::string& n) {
    std::optional<std::string> v = I.var(t, n);
    std::string s = v ? *v : "";
    if (escape_quotes) {
      std::string e;
      for (char c : s) {
        if (c == '"') e += '\\';
        e += c;
      }
      return e;
    }
    return s;
  };
  // #cmakedefine lines first
  std::string text;
  {
    std::istringstream ss(in);
    std::string line;
    bool first = true;
    while (std::getline(ss, line)) {
      if (!first) text += '\n';
      first = false;
      std::size_t q = line.find_first_not_of(" \t");
      if (q != std::string::npos && line.compare(q, 14, "#cmakedefine01") == 0) {
        std::istringstream ls(line.substr(q + 14));
        std::string n;
        ls >> n;
        std::optional<std::string> v = I.var(t, n);
        text += line.substr(0, q) + "#define " + n + " " + (v && !is_off(*v) ? "1" : "0");
        continue;
      }
      if (q != std::string::npos && line.compare(q, 12, "#cmakedefine") == 0) {
        std::string rest = line.substr(q + 12);
        std::size_t s0 = rest.find_first_not_of(" \t");
        std::size_t s1 = rest.find_first_of(" \t", s0);
        std::string n = s0 == std::string::npos ? "" : rest.substr(s0, s1 - s0);
        std::optional<std::string> v = I.var(t, n);
        if (v && !is_off(*v)) text += line.substr(0, q) + "#define" + rest;
        else text += line.substr(0, q) + "/* #undef " + n + " */";
        continue;
      }
      text += line;
    }
    if (!in.empty() && in.back() == '\n') text += '\n';
  }
  while (p < text.size()) {
    char c = text[p];
    if (c == '@') {
      std::size_t e = text.find('@', p + 1);
      if (e != std::string::npos) {
        std::string n = text.substr(p + 1, e - p - 1);
        bool ok = !n.empty() && std::all_of(n.begin(), n.end(), [](char x) {
          return std::isalnum(static_cast<unsigned char>(x)) || x == '_' || x == '.' || x == '-' || x == '/' || x == '+';
        });
        if (ok) {
          out += val(n);
          p = e + 1;
          continue;
        }
      }
    }
    if (!at_only && c == '$' && p + 1 < text.size() && text[p + 1] == '{') {
      std::size_t e = text.find('}', p + 2);
      if (e != std::string::npos) {
        out += val(text.substr(p + 2, e - p - 2));
        p = e + 1;
        continue;
      }
    }
    out += c;
    ++p;
  }
  return out;
}

std::string sh_quote(const std::string& s) {
  std::string o = "'";
  for (char ch : s) {
    if (ch == '\'') o += "'\\''";
    else o += ch;
  }
  return o + "'";
}

struct ShellRun {
  int status = -1;
  std::string out;
};

ShellRun run_shell(const std::string& cmd) {
  ShellRun r;
  FILE* p = popen((cmd + " 2>&1").c_str(), "r");
  if (!p) return r;
  char buf[4096];
  for (std::size_t n; (n = std::fread(buf, 1, sizeof buf, p)) > 0;) r.out.append(buf, n);
  int st = pclose(p);
  r.status = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
  return r;
}

// ---- string(JSON): the documents are read by nfcpoly's JSON (lib/poly/nfcpoly.hpp, RFC 8259) ----
// string(JSON <out> [ERROR_VARIABLE <err>] GET|TYPE|LENGTH|MEMBER|EQUAL <json> ...): a path is member names (object) or
// indexes (array), each argument taken as an index when the value at that point is an array.
struct JsonFailure {
  std::string message;
};

nfcpoly::Json json_walk(const nfcpoly::Json& doc, const std::vector<std::string>& path, std::size_t n) {
  nfcpoly::Json v = doc;
  for (std::size_t k = 0; k < n; ++k) {
    const std::string& p = path[k];
    if (v.type() == nfcpoly::Json::Arr) {
      char* end = nullptr;
      long long i = std::strtoll(p.c_str(), &end, 10);
      if (p.empty() || *end != '\0' || i < 0 || static_cast<std::size_t>(i) >= v.size())
        throw JsonFailure{"array index " + p + " is out of range or not a number"};
      v = v.at(static_cast<std::size_t>(i));
    } else if (v.type() == nfcpoly::Json::Obj) {
      std::optional<nfcpoly::Json> m = v.find(p);
      if (!m) throw JsonFailure{"member \"" + p + "\" not found"};
      v = *m;
    } else {
      throw JsonFailure{"member \"" + p + "\" of a value that is not an array or object"};
    }
  }
  return v;
}

std::string json_type_name(const nfcpoly::Json& v) {
  switch (v.type()) {
    case nfcpoly::Json::Null: return "NULL";
    case nfcpoly::Json::True:
    case nfcpoly::Json::False: return "BOOLEAN";
    case nfcpoly::Json::Int:
    case nfcpoly::Json::Num: return "NUMBER";
    case nfcpoly::Json::Str: return "STRING";
    case nfcpoly::Json::Arr: return "ARRAY";
    case nfcpoly::Json::Obj: return "OBJECT";
  }
  return "NULL";
}

void b_string_json(Impl& I, Task& t, Args& a) {
  // a[0] is JSON, a[1] the output variable
  need(a, 3, "string");
  std::size_t k = 2;
  std::string err_var;
  if (a[k] == "ERROR_VARIABLE") {
    need(a, k + 4, "string");
    err_var = a[k + 1];
    k += 2;
  }
  need(a, k + 2, "string");
  const std::string mode = a[k], json = a[k + 1];
  std::vector<std::string> path(a.begin() + static_cast<std::ptrdiff_t>(k + 2), a.end());
  std::string result, error;
  try {
    nfcpoly::Json doc;
    try {
      doc = nfcpoly::Json::parse(json);
    } catch (const nfcpoly::JsonError& e) {
      throw JsonFailure{e.what()};
    }
    if (mode == "GET") {
      nfcpoly::Json v = json_walk(doc, path, path.size());
      switch (v.type()) {
        case nfcpoly::Json::Null: result = ""; break;
        case nfcpoly::Json::Str: result = std::string(v.string()); break;
        case nfcpoly::Json::True: result = "ON"; break;
        case nfcpoly::Json::False: result = "OFF"; break;
        default: result = v.encode(); break;  // numbers and containers as their JSON text
      }
    } else if (mode == "TYPE") {
      result = json_type_name(json_walk(doc, path, path.size()));
    } else if (mode == "LENGTH") {
      nfcpoly::Json v = json_walk(doc, path, path.size());
      if (!v.is_container()) throw JsonFailure{"JSON value is not an array or object"};
      result = std::to_string(v.size());
    } else if (mode == "MEMBER") {
      // MEMBER <json> [<member|index>...] <index>: the name of the index-th member of the object at the path
      if (path.empty()) throw JsonFailure{"MEMBER needs an index"};
      nfcpoly::Json v = json_walk(doc, path, path.size() - 1);
      if (v.type() != nfcpoly::Json::Obj) throw JsonFailure{"JSON value is not an object"};
      char* end = nullptr;
      long long i = std::strtoll(path.back().c_str(), &end, 10);
      if (*end != '\0' || i < 0 || static_cast<std::size_t>(i) >= v.size()) throw JsonFailure{"member index out of range"};
      result = v.key(static_cast<std::size_t>(i));
    } else if (mode == "EQUAL") {
      // EQUAL <json2>: the same document, compared as compact JSON text
      if (path.size() != 1) throw JsonFailure{"EQUAL takes one JSON string"};
      nfcpoly::Json other;
      try {
        other = nfcpoly::Json::parse(path[0]);
      } catch (const nfcpoly::JsonError& e) {
        throw JsonFailure{e.what()};
      }
      result = doc.encode() == other.encode() ? "TRUE" : "FALSE";
    } else {
      throw JsonFailure{"sub-command " + mode + " is not supported"};
    }
  } catch (const JsonFailure& f) {
    error = f.message;
  } catch (const nfcpoly::JsonError& e) {
    error = e.what();
  }
  if (!error.empty() && err_var.empty()) err("string(JSON) " + mode + ": " + error);
  I.set_var(t, a[1], error.empty() ? result : std::string());
  if (!err_var.empty()) I.set_var(t, err_var, error);
}

void b_string(Impl& I, Task& t, const Cmd&, Args& a) {
  need(a, 1, "string");
  const std::string& sub = a[0];
  auto out = [&](const std::string& var, const std::string& v) { I.set_var(t, var, v); };
  if (sub == "APPEND" || sub == "PREPEND") {
    need(a, 2, "string");
    std::optional<std::string> cur = I.var(t, a[1]);
    std::string add = join(a, 2, std::string::npos, "");
    if (a.size() == 2) return;
    out(a[1], sub == "APPEND" ? (cur ? *cur : "") + add : add + (cur ? *cur : ""));
  } else if (sub == "CONCAT") {
    need(a, 2, "string");
    out(a[1], join(a, 2, std::string::npos, ""));
  } else if (sub == "JOIN") {
    need(a, 3, "string");
    out(a[2], join(a, 3, std::string::npos, a[1].c_str()));
  } else if (sub == "LENGTH") {
    need(a, 3, "string");
    out(a[2], std::to_string(a[1].size()));
  } else if (sub == "SUBSTRING") {
    need(a, 5, "string");
    long long b = std::atoll(a[2].c_str()), n = std::atoll(a[3].c_str());
    long long len = static_cast<long long>(a[1].size());
    if (b < 0 || b > len) err("string begin index: " + a[2] + " is out of range 0 - " + std::to_string(len));
    if (n < -1) err("string length: " + a[3] + " should be -1 or greater");
    out(a[4], n == -1 ? a[1].substr(static_cast<std::size_t>(b)) : a[1].substr(static_cast<std::size_t>(b), static_cast<std::size_t>(n)));
  } else if (sub == "FIND") {
    need(a, 4, "string");
    bool rev = a.size() > 4 && a[4] == "REVERSE";
    std::size_t p = rev ? a[1].rfind(a[2]) : a[1].find(a[2]);
    out(a[3], p == std::string::npos ? "-1" : std::to_string(p));
  } else if (sub == "REPLACE") {
    need(a, 4, "string");
    std::string in = join(a, 4, std::string::npos, ""), res;
    const std::string& m = a[1];
    if (m.empty()) res = in;
    else {
      std::size_t p = 0, q;
      while ((q = in.find(m, p)) != std::string::npos) {
        res += in.substr(p, q - p) + a[2];
        p = q + m.size();
      }
      res += in.substr(p);
    }
    out(a[3], res);
  } else if (sub == "TOLOWER" || sub == "TOUPPER") {
    need(a, 3, "string");
    out(a[2], sub == "TOLOWER" ? lower(a[1]) : upper(a[1]));
  } else if (sub == "STRIP") {
    need(a, 3, "string");
    std::size_t b = a[1].find_first_not_of(" \t\r\n\f\v"), e = a[1].find_last_not_of(" \t\r\n\f\v");
    out(a[2], b == std::string::npos ? "" : a[1].substr(b, e - b + 1));
  } else if (sub == "REPEAT") {
    need(a, 4, "string");
    long long n = std::atoll(a[2].c_str());
    if (n < 0) err("string times count is less than zero");
    std::string r;
    for (long long k = 0; k < n; ++k) r += a[1];
    out(a[3], r);
  } else if (sub == "COMPARE") {
    need(a, 5, "string");
    const std::string& op = a[1];
    int c = a[2].compare(a[3]);
    bool r = op == "LESS" ? c < 0 : op == "GREATER" ? c > 0 : op == "EQUAL" ? c == 0 : op == "NOTEQUAL" ? c != 0
           : op == "LESS_EQUAL" ? c <= 0 : op == "GREATER_EQUAL" ? c >= 0 : (err("string sub-command COMPARE does not recognize mode " + op), false);
    out(a[4], r ? "1" : "0");
  } else if (sub == "REGEX") {
    need(a, 4, "string");
    const std::string& mode = a[1];
    Regex re = make_regex(a[2]);
    if (mode == "MATCH") {
      std::string in = join(a, 4, std::string::npos, "");
      Regex::Match m;
      if (re.search(in, m)) {
        set_matches(I, t, in, &m);
        out(a[3], m.str(in));
      } else {
        set_matches(I, t, in, nullptr);
        out(a[3], "");
      }
    } else if (mode == "MATCHALL") {
      std::string in = join(a, 4, std::string::npos, "");
      std::vector<std::string> all;
      Regex::Match m, last;
      for (std::size_t from = 0; re.search(in, m, from); from = m.end()) {
        if (m.end() == m.begin()) err("string sub-command REGEX, mode MATCHALL regex \"" + a[2] + "\" matched an empty string.");
        all.push_back(m.str(in));
        last = m;
      }
      set_matches(I, t, in, all.empty() ? nullptr : &last);
      out(a[3], join(all));
    } else if (mode == "REPLACE") {
      need(a, 5, "string");
      std::string in = join(a, 5, std::string::npos, "");
      out(a[4], regex_replace_cmake(in, re, a[3]));
    } else {
      err("string sub-command REGEX does not recognize mode " + mode);
    }
  } else if (sub == "ASCII") {
    need(a, 3, "string");
    std::string r;
    for (std::size_t k = 1; k + 1 < a.size(); ++k) {
      long n = std::atol(a[k].c_str());
      if (n < 0 || n > 255) err("Character with code " + a[k] + " does not exist.");
      r += static_cast<char>(n);
    }
    out(a.back(), r);
  } else if (sub == "HEX") {
    need(a, 3, "string");
    static const char* d = "0123456789abcdef";
    std::string r;
    for (unsigned char c : a[1]) {
      r += d[c >> 4];
      r += d[c & 15];
    }
    out(a[2], r);
  } else if (sub == "MAKE_C_IDENTIFIER") {
    need(a, 3, "string");
    std::string r;
    if (!a[1].empty() && std::isdigit(static_cast<unsigned char>(a[1][0]))) r += '_';
    for (char c : a[1]) r += std::isalnum(static_cast<unsigned char>(c)) ? c : '_';
    out(a[2], r);
  } else if (sub == "GENEX_STRIP") {
    need(a, 3, "string");
    std::string r;
    int depth = 0;
    for (std::size_t k = 0; k < a[1].size(); ++k) {
      if (a[1].compare(k, 2, "$<") == 0) {
        ++depth;
        ++k;
        continue;
      }
      if (depth && a[1][k] == '>') {
        --depth;
        continue;
      }
      if (!depth) r += a[1][k];
    }
    out(a[2], r);
  } else if (sub == "MD5" || sub == "SHA1" || sub == "SHA224" || sub == "SHA256" || sub == "SHA384" || sub == "SHA512") {
    // string(<HASH> <out> <input>): the digest, from the host's <hash>sum tool (no hashing code of our own)
    need(a, 3, "string");
    std::string tool = sub == "MD5" ? "md5sum" : sub == "SHA1" ? "sha1sum" : "sha" + sub.substr(3) + "sum";
    ShellRun r = run_shell("printf '%s' " + sh_quote(a[2]) + " | " + tool + " | cut -d' ' -f1");
    if (r.status != 0) err("string " + sub + " failed: " + r.out);
    while (!r.out.empty() && (r.out.back() == '\n' || r.out.back() == '\r')) r.out.pop_back();
    out(a[1], r.out);
  } else if (sub == "JSON") {
    b_string_json(I, t, a);
  } else if (sub == "TIMESTAMP") {
    // as cmake: the time now, or SOURCE_DATE_EPOCH (seconds, UTC) when it is set
    need(a, 2, "string");
    std::string fmt = "%Y-%m-%dT%H:%M:%S";
    bool utc = false;
    for (std::size_t k = 2; k < a.size(); ++k) {
      if (a[k] == "UTC") utc = true;
      else if (k == 2) fmt = a[k];
    }
    std::time_t now = std::time(nullptr);
    if (const char* e = std::getenv("SOURCE_DATE_EPOCH"); e && *e) {
      now = static_cast<std::time_t>(std::atoll(e));
      utc = true;
    }
    std::tm tmv{};
    if (utc) gmtime_r(&now, &tmv);
    else localtime_r(&now, &tmv);
    char buf[512];
    std::size_t n = std::strftime(buf, sizeof buf, fmt.c_str(), &tmv);
    out(a[1], std::string(buf, n));
  } else if (sub == "CONFIGURE") {
    need(a, 3, "string");
    bool at_only = false, esc = false;
    for (std::size_t k = 3; k < a.size(); ++k) {
      if (a[k] == "@ONLY") at_only = true;
      else if (a[k] == "ESCAPE_QUOTES") esc = true;
    }
    out(a[2], configure(I, t, a[1], at_only, esc));
  } else {
    err("string does not recognize sub-command " + sub);
  }
}

// ---- list -------------------------------------------------------------------------------------------------------------
long long list_index(const std::string& s, std::size_t n, const char* what) {
  char* e = nullptr;
  long long i = std::strtoll(s.c_str(), &e, 10);
  if (s.empty() || *e) err(std::string("list index: ") + s + " is not a valid index");
  long long sz = static_cast<long long>(n);
  if (i < 0) i += sz;
  if (i < 0 || i >= sz) {
    (void)what;
    err("list index: " + s + " out of range (-" + std::to_string(sz) + ", " + std::to_string(sz - 1) + ")");
  }
  return i;
}

bool natural_less(const std::string& a, const std::string& b) {
  std::size_t i = 0, j = 0;
  while (i < a.size() && j < b.size()) {
    if (std::isdigit(static_cast<unsigned char>(a[i])) && std::isdigit(static_cast<unsigned char>(b[j]))) {
      std::size_t i2 = i, j2 = j;
      while (i2 < a.size() && std::isdigit(static_cast<unsigned char>(a[i2]))) ++i2;
      while (j2 < b.size() && std::isdigit(static_cast<unsigned char>(b[j2]))) ++j2;
      std::string x = a.substr(i, i2 - i), y = b.substr(j, j2 - j);
      x.erase(0, std::min(x.find_first_not_of('0'), x.size()));
      y.erase(0, std::min(y.find_first_not_of('0'), y.size()));
      if (x.size() != y.size()) return x.size() < y.size();
      if (x != y) return x < y;
      i = i2;
      j = j2;
      continue;
    }
    if (a[i] != b[j]) return a[i] < b[j];
    ++i;
    ++j;
  }
  return a.size() - i < b.size() - j;
}

void b_list(Impl& I, Task& t, const Cmd&, Args& a) {
  need(a, 2, "list");
  const std::string& sub = a[0];
  const std::string& var = a[1];
  std::vector<std::string> L = list_of(I, t, var);
  auto store = [&](const std::vector<std::string>& v) { I.set_var(t, var, join(v)); };
  if (sub == "LENGTH") {
    need(a, 3, "list");
    I.set_var(t, a[2], std::to_string(L.size()));
  } else if (sub == "GET") {
    need(a, 4, "list");
    if (L.empty()) err("list GET given empty list");
    std::vector<std::string> r;
    for (std::size_t k = 2; k + 1 < a.size(); ++k) r.push_back(L[static_cast<std::size_t>(list_index(a[k], L.size(), "GET"))]);
    I.set_var(t, a.back(), join(r));
  } else if (sub == "JOIN") {
    need(a, 4, "list");
    I.set_var(t, a[3], join(L, 0, std::string::npos, a[2].c_str()));
  } else if (sub == "SUBLIST") {
    need(a, 5, "list");
    long long b = std::atoll(a[2].c_str()), n = std::atoll(a[3].c_str());
    long long sz = static_cast<long long>(L.size());
    if (b < 0 || (b >= sz && !(b == 0 && sz == 0) && b != sz)) err("list begin index: " + a[2] + " is out of range 0 - " + std::to_string(sz - 1));
    if (n < -1) err("list length: " + a[3] + " should be -1 or greater");
    long long e = n == -1 || b + n > sz ? sz : b + n;
    std::vector<std::string> r(L.begin() + b, L.begin() + e);
    I.set_var(t, a[4], join(r));
  } else if (sub == "FIND") {
    need(a, 4, "list");
    auto it = std::find(L.begin(), L.end(), a[2]);
    I.set_var(t, a[3], it == L.end() ? "-1" : std::to_string(it - L.begin()));
  } else if (sub == "APPEND" || sub == "PREPEND") {
    if (a.size() == 2) return;
    std::optional<std::string> cur = I.var(t, var);
    std::string add = join(a, 2);
    if (!cur || cur->empty()) I.set_var(t, var, add);
    else I.set_var(t, var, sub == "APPEND" ? *cur + ";" + add : add + ";" + *cur);
  } else if (sub == "INSERT") {
    need(a, 3, "list");
    long long i = std::atoll(a[2].c_str()), sz = static_cast<long long>(L.size());
    if (i < 0) i += sz;
    if (i < 0 || i > sz) err("list index: " + a[2] + " out of range (-" + std::to_string(sz) + ", " + std::to_string(sz) + ")");
    L.insert(L.begin() + i, a.begin() + 3, a.end());
    store(L);
  } else if (sub == "POP_BACK" || sub == "POP_FRONT") {
    bool back = sub == "POP_BACK";
    if (a.size() == 2) {
      if (!L.empty()) {
        if (back) L.pop_back();
        else L.erase(L.begin());
      }
    } else {
      for (std::size_t k = 2; k < a.size(); ++k) {
        if (L.empty()) {
          I.unset_var(t, a[k]);
          continue;
        }
        I.set_var(t, a[k], back ? L.back() : L.front());
        if (back) L.pop_back();
        else L.erase(L.begin());
      }
    }
    if (I.var(t, var)) store(L);
  } else if (sub == "REMOVE_ITEM") {
    for (std::size_t k = 2; k < a.size(); ++k) L.erase(std::remove(L.begin(), L.end(), a[k]), L.end());
    if (I.var(t, var)) store(L);
  } else if (sub == "REMOVE_AT") {
    std::set<long long> idx;
    for (std::size_t k = 2; k < a.size(); ++k) idx.insert(list_index(a[k], L.size(), "REMOVE_AT"));
    std::vector<std::string> r;
    for (std::size_t k = 0; k < L.size(); ++k)
      if (!idx.count(static_cast<long long>(k))) r.push_back(L[k]);
    store(r);
  } else if (sub == "REMOVE_DUPLICATES") {
    std::vector<std::string> r;
    std::set<std::string> seen;
    for (auto& e : L)
      if (seen.insert(e).second) r.push_back(e);
    if (I.var(t, var)) store(r);
  } else if (sub == "REVERSE") {
    std::reverse(L.begin(), L.end());
    if (I.var(t, var)) store(L);
  } else if (sub == "SORT") {
    std::string cmp = "STRING", ord = "ASCENDING";
    bool insens = false;
    for (std::size_t k = 2; k + 1 < a.size(); k += 2) {
      if (a[k] == "COMPARE") cmp = a[k + 1];
      else if (a[k] == "CASE") insens = a[k + 1] == "INSENSITIVE";
      else if (a[k] == "ORDER") ord = a[k + 1];
      else err("list sub-command SORT option \"" + a[k] + "\" is unknown");
    }
    auto key = [&](std::string s) {
      if (cmp == "FILE_BASENAME") {
        std::size_t p = s.find_last_of('/');
        if (p != std::string::npos) s = s.substr(p + 1);
      }
      return insens ? lower(s) : s;
    };
    std::stable_sort(L.begin(), L.end(), [&](const std::string& x, const std::string& y) {
      std::string p = key(x), q = key(y);
      return cmp == "NATURAL" ? natural_less(p, q) : p < q;
    });
    if (ord == "DESCENDING") std::reverse(L.begin(), L.end());
    if (I.var(t, var)) store(L);
  } else if (sub == "FILTER") {
    if (a.size() != 5 || a[3] != "REGEX" || (a[2] != "INCLUDE" && a[2] != "EXCLUDE")) err("list sub-command FILTER requires INCLUDE|EXCLUDE REGEX <regex>");
    Regex re = make_regex(a[4]);
    bool inc = a[2] == "INCLUDE";
    std::vector<std::string> r;
    for (auto& e : L)
      if (re.search(e) == inc) r.push_back(e);
    if (I.var(t, var)) store(r);
  } else if (sub == "TRANSFORM") {
    need(a, 3, "list");
    std::string action = a[2];
    std::size_t k = 3;
    std::vector<std::string> aa;
    int nargs = action == "APPEND" || action == "PREPEND" ? 1 : action == "REPLACE" ? 2 : 0;
    for (int n = 0; n < nargs; ++n) {
      if (k >= a.size()) err("list sub-command TRANSFORM, action " + action + " expects " + std::to_string(nargs) + " argument(s).");
      aa.push_back(a[k++]);
    }
    std::vector<bool> sel(L.size(), true);
    std::string outv = var;
    while (k < a.size()) {
      if (a[k] == "OUTPUT_VARIABLE" && k + 1 < a.size()) {
        outv = a[k + 1];
        k += 2;
      } else if (a[k] == "AT") {
        std::fill(sel.begin(), sel.end(), false);
        for (++k; k < a.size() && a[k] != "OUTPUT_VARIABLE"; ++k) sel[static_cast<std::size_t>(list_index(a[k], L.size(), "AT"))] = true;
      } else if (a[k] == "FOR") {
        std::vector<long long> n;
        for (++k; k < a.size() && a[k] != "OUTPUT_VARIABLE"; ++k) n.push_back(std::atoll(a[k].c_str()));
        if (n.size() < 2) err("list sub-command TRANSFORM, selector FOR expects, at least, two arguments.");
        long long step = n.size() > 2 ? n[2] : 1;
        long long sz = static_cast<long long>(L.size());
        if (n[0] < 0) n[0] += sz;
        if (n[1] < 0) n[1] += sz;
        std::fill(sel.begin(), sel.end(), false);
        for (long long i = n[0]; i <= n[1] && i < sz; i += step) sel[static_cast<std::size_t>(i)] = true;
      } else if (a[k] == "REGEX" && k + 1 < a.size()) {
        Regex re = make_regex(a[k + 1]);
        for (std::size_t i = 0; i < L.size(); ++i) sel[i] = re.search(L[i]);
        k += 2;
      } else {
        err("list sub-command TRANSFORM, '" + a[k] + "': unexpected argument(s).");
      }
    }
    Regex rre;
    if (action == "REPLACE") rre = make_regex(aa[0]);
    for (std::size_t i = 0; i < L.size(); ++i) {
      if (!sel[i]) continue;
      std::string& e = L[i];
      if (action == "APPEND") e += aa[0];
      else if (action == "PREPEND") e = aa[0] + e;
      else if (action == "TOLOWER") e = lower(e);
      else if (action == "TOUPPER") e = upper(e);
      else if (action == "STRIP") {
        std::size_t b = e.find_first_not_of(" \t\r\n"), f = e.find_last_not_of(" \t\r\n");
        e = b == std::string::npos ? "" : e.substr(b, f - b + 1);
      } else if (action == "GENEX_STRIP") {
        Args g{"GENEX_STRIP", e, "__nfcast_tmp"};
        b_string(I, t, Cmd(), g);
        e = *I.var(t, "__nfcast_tmp");
        I.unset_var(t, "__nfcast_tmp");
      } else if (action == "REPLACE") e = regex_replace_cmake(e, rre, aa[1]);
      else err("list sub-command TRANSFORM, " + action + " invalid action.");
    }
    I.set_var(t, outv, join(L));
  } else {
    err("list does not recognize sub-command " + sub);
  }
}

// ---- cmake_parse_arguments ------------------------------------------------------------------------------------------------
void b_cmake_parse_arguments(Impl& I, Task& t, const Cmd&, Args& a) {
  std::size_t k = 0;
  bool parse_argv = !a.empty() && a[0] == "PARSE_ARGV";
  long long argv_from = 0;
  if (parse_argv) {
    need(a, 6, "cmake_parse_arguments");
    argv_from = std::atoll(a[1].c_str());
    k = 2;
  } else {
    need(a, 4, "cmake_parse_arguments");
  }
  std::string prefix = a[k];
  std::vector<std::string> opts = State::split_list(a[k + 1]), ones = State::split_list(a[k + 2]),
                           multis = State::split_list(a[k + 3]);
  std::vector<std::string> in;
  if (parse_argv) {
    std::optional<std::string> argc = I.var(t, "ARGC");
    if (!argc) err("PARSE_ARGV called from outside a function");
    long long n = std::atoll(argc->c_str());
    for (long long i = argv_from; i < n; ++i) {
      std::optional<std::string> v = I.var(t, "ARGV" + std::to_string(i));
      in.push_back(v ? *v : "");
    }
  } else {
    for (std::size_t i = k + 4; i < a.size(); ++i)
      for (std::string& item : State::split_list(a[i])) in.push_back(std::move(item));
  }
  std::map<std::string, std::vector<std::string>> vals;
  std::map<std::string, bool> seen;
  std::vector<std::string> unparsed, missing;
  enum { None, One, Multi } mode = None;
  std::string cur;
  auto kind = [&](const std::string& s) {
    if (std::find(opts.begin(), opts.end(), s) != opts.end()) return 1;
    if (std::find(ones.begin(), ones.end(), s) != ones.end()) return 2;
    if (std::find(multis.begin(), multis.end(), s) != multis.end()) return 3;
    return 0;
  };
  auto close = [&]() {
    if ((mode == One || mode == Multi) && vals[cur].empty()) missing.push_back(cur);
  };
  for (const std::string& arg : in) {
    int kd = kind(arg);
    if (kd) {
      close();
      if (kd == 1) {
        seen[arg] = true;
        mode = None;
      } else {
        cur = arg;
        vals[cur].clear();
        seen[cur] = true;
        mode = kd == 2 ? One : Multi;
      }
      continue;
    }
    if (mode == One) {
      vals[cur].push_back(arg);
      mode = None;
    } else if (mode == Multi) {
      vals[cur].push_back(arg);
    } else {
      unparsed.push_back(arg);
    }
  }
  close();
  for (auto& o : opts) I.set_var(t, prefix + "_" + o, seen[o] ? "TRUE" : "FALSE");
  for (auto& o : ones) {
    if (seen[o] && !vals[o].empty()) I.set_var(t, prefix + "_" + o, vals[o][0]);
    else I.unset_var(t, prefix + "_" + o);
  }
  for (auto& o : multis) {
    if (seen[o] && !vals[o].empty()) I.set_var(t, prefix + "_" + o, State::join_list(vals[o]));
    else I.unset_var(t, prefix + "_" + o);
  }
  if (!unparsed.empty()) I.set_var(t, prefix + "_UNPARSED_ARGUMENTS", parse_argv ? State::join_list(unparsed) : join(unparsed));
  else I.unset_var(t, prefix + "_UNPARSED_ARGUMENTS");
  if (!missing.empty()) I.set_var(t, prefix + "_KEYWORDS_MISSING_VALUES", join(missing));
  else I.unset_var(t, prefix + "_KEYWORDS_MISSING_VALUES");
}

// ---- include, add_subdirectory, cmake_language ----------------------------------------------------------------------
void enter_file(Impl& I, Task& t, CodeP code, Frame::Kind kind, ScopeP scope, Dir* dir, const std::string& path, int line) {
  Frame f;
  f.kind = kind;
  f.end = static_cast<int>(code->cmds.size());
  f.code = std::move(code);
  f.scope = scope;
  f.dir = dir;
  f.call_line = line;
  if (kind == Frame::Include) f.call_at = I.where(t);
  f.fn_name = t.frames.back().fn_name;
  std::size_t sl = path.find_last_of('/');
  std::string d = sl == std::string::npos ? std::string(".") : path.substr(0, sl);
  for (const char* n : {"CMAKE_CURRENT_LIST_FILE", "CMAKE_CURRENT_LIST_DIR"}) f.restore.emplace_back(n, Impl::save_slot(*scope, n));
  if (kind == Frame::Include) {
    scope->vars["CMAKE_CURRENT_LIST_FILE"] = Slot{Slot::Value, path, nullptr};
    scope->vars["CMAKE_CURRENT_LIST_DIR"] = Slot{Slot::Value, d, nullptr};
  } else {
    f.restore.clear();
    I.write(t.id, *scope, "CMAKE_CURRENT_LIST_FILE", path);
    I.write(t.id, *scope, "CMAKE_CURRENT_LIST_DIR", d);
  }
  t.frames.push_back(std::move(f));
}

void b_include(Impl& I, Task& t, const Cmd& c, Args& a) {
  need(a, 1, "include");
  bool optional = false;
  std::string result_var;
  for (std::size_t k = 1; k < a.size(); ++k) {
    if (a[k] == "OPTIONAL") optional = true;
    else if (a[k] == "RESULT_VARIABLE" && k + 1 < a.size()) result_var = a[++k];
    else if (a[k] == "NO_POLICY_SCOPE") {
    } else err("include called with invalid argument: " + a[k]);
  }
  std::string path;
  std::string f = a[0];
  // a name without a dot is a module, possibly in a subdirectory of the module path (Internal/CheckSourceCompiles)
  bool is_module = f.find('.') == std::string::npos;
  if (is_module) {
    for (const std::string& m : list_of(I, t, "CMAKE_MODULE_PATH")) {
      std::string p = I.abs_path(cur_source(I, t), m + "/" + f + ".cmake");
      std::string tmp;
      if (read_text(I, p, tmp)) {
        path = p;
        break;
      }
    }
    // then CMake's own modules, as cmake searches them (CMAKE_ROOT/Modules)
    if (path.empty()) {
      if (std::optional<std::string> root = I.var(t, "CMAKE_ROOT"); root && !root->empty()) {
        std::string p = *root + "/Modules/" + f + ".cmake", tmp;
        if (read_text(I, p, tmp)) path = p;
      }
    }
    if (path.empty() && f.find('/') != std::string::npos) path = I.abs_path(cur_source(I, t), f);  // a path without a dot
  } else {
    path = I.abs_path(cur_source(I, t), f);
  }
  std::string e;
  CodeP code = path.empty() ? nullptr : I.load_file(path, e);
  if (!code) {
    if (!result_var.empty()) I.set_var(t, result_var, "NOTFOUND");
    if (optional) return;
    if (!e.empty() && e.compare(0, 11, "cannot read") != 0) err(e);
    err("include could not find requested file:\n\n  " + f);
  }
  if (!result_var.empty()) I.set_var(t, result_var, path);
  enter_file(I, t, code, Frame::Include, t.frames.back().scope, I.dir_of(t), path, c.line);
}

// ---- try_compile and try_run: the compile checks of CMake's Check* modules ----
// The sources are compiled and linked with the compiler the cache names (CMAKE_C_COMPILER / CMAKE_CXX_COMPILER, flags from
// CMAKE_<LANG>_FLAGS), in a directory under the given binary directory; try_run also runs the program. Only a plain
// compile-and-link is done: no try_compile project, no CMAKE_TRY_COMPILE_* policy.
struct TryOpts {
  std::string bindir, out_var, run_out_var, compile_out_var, copy_file;
  std::vector<std::string> srcs, flags, defs, libs, link_opts, run_args;
};

bool try_keyword(const std::string& k) {
  static const std::set<std::string> kw = {"CMAKE_FLAGS", "COMPILE_DEFINITIONS", "LINK_LIBRARIES", "LINK_OPTIONS",
                                           "OUTPUT_VARIABLE", "COMPILE_OUTPUT_VARIABLE", "RUN_OUTPUT_VARIABLE",
                                           "CXX_STANDARD", "C_STANDARD", "CXX_STANDARD_REQUIRED", "C_STANDARD_REQUIRED",
                                           "CXX_EXTENSIONS", "C_EXTENSIONS", "COPY_FILE", "COPY_FILE_ONLY", "SOURCES",
                                           "ARGS", "NO_CACHE", "LOG_DESCRIPTION", "__CMAKE_INTERNAL"};
  return kw.count(k) != 0;
}

// The keyword sections of try_compile / try_run, from a[first].
// One item of try_compile's LINK_LIBRARIES on the compiler's command line.
void try_library(Impl& I, std::vector<std::string>& out, const std::string& l, int depth) {
  if (l.empty() || depth > 8 || l == "debug" || l == "optimized" || l == "general") return;
  if (Target* tg = I.find_target(l)) {
    if (!tg->alias_of.empty()) return try_library(I, out, tg->alias_of, depth + 1);
    if (const std::string at = imported_location(*tg, ""); !at.empty()) out.push_back(sh_quote(at));
    for (const char* p : {"INTERFACE_LINK_OPTIONS", "INTERFACE_LINK_LIBRARIES"})
      if (auto it = tg->props.find(p); it != tg->props.end())
        for (const std::string& x : State::split_list(it->second)) try_library(I, out, x, depth + 1);
    return;
  }
  if (l.compare(0, 2, "$<") == 0 || l.find("::") != std::string::npos) return;
  out.push_back(sh_quote(l[0] == '-' || l.find('/') != std::string::npos ? l : "-l" + l));
}

TryOpts try_options(Impl& I, Task& t, Args& a, std::size_t first, const char* cmd) {
  TryOpts o;
  std::string section;
  for (std::size_t k = first; k < a.size(); ++k) {
    const std::string& x = a[k];
    if (try_keyword(x)) {
      section = x;
      continue;
    }
    if (section == "SOURCES") o.srcs.push_back(I.abs_path(cur_source(I, t), x));
    else if (section == "CMAKE_FLAGS") {
      // -DNAME[:TYPE]=VALUE: the ones that matter here are the include directories, definitions, libraries and flags
      if (x.compare(0, 2, "-D") != 0) continue;
      std::size_t eq = x.find('=');
      std::string name = x.substr(2, eq == std::string::npos ? std::string::npos : eq - 2);
      if (std::size_t colon = name.find(':'); colon != std::string::npos) name.resize(colon);
      std::string value = eq == std::string::npos ? "" : x.substr(eq + 1);
      if (name == "INCLUDE_DIRECTORIES") {
        for (const std::string& d : State::split_list(value)) o.flags.push_back("-I" + sh_quote(d));
      } else if (name == "COMPILE_DEFINITIONS") {
        for (const std::string& d : State::split_list(value)) o.defs.push_back(sh_quote(d));  // flags, as written
      } else if (name == "LINK_LIBRARIES") {
        for (const std::string& l : State::split_list(value)) try_library(I, o.libs, l, 0);
      } else if (name.size() > 6 && name.compare(0, 5, "CMAKE") == 0 && name.find("FLAGS") != std::string::npos) {
        o.flags.push_back(value);
      }
    } else if (section == "COMPILE_DEFINITIONS") {
      for (const std::string& d : State::split_list(x)) o.defs.push_back(sh_quote(d));
    }
    else if (section == "LINK_LIBRARIES") {
      for (const std::string& l : State::split_list(x)) try_library(I, o.libs, l, 0);
    }
    else if (section == "LINK_OPTIONS") o.link_opts.push_back(sh_quote(x));
    else if (section == "ARGS") o.run_args.push_back(sh_quote(x));
    else if (section == "OUTPUT_VARIABLE") o.out_var = x, section.clear();
    else if (section == "RUN_OUTPUT_VARIABLE") o.run_out_var = x, section.clear();
    else if (section == "COMPILE_OUTPUT_VARIABLE") o.compile_out_var = x, section.clear();
    else if (section == "COPY_FILE") o.copy_file = x, section.clear();
    else if (section == "CXX_STANDARD" || section == "C_STANDARD") section.clear();
  }
  (void)cmd;
  return o;
}

// Compiles and links o.srcs into an executable under bindir; returns the exit status of the compile and the output.
ShellRun try_build(Impl& I, Task& t, const TryOpts& o, const std::string& exe) {
  std::string cmd;
  bool c_only = true;
  for (const std::string& src : o.srcs) {
    std::string ext = src.substr(src.rfind('.') == std::string::npos ? src.size() : src.rfind('.'));
    if (ext != ".c") c_only = false;
  }
  std::string lang = c_only ? "C" : "CXX";
  std::string compiler = I.var(t, "CMAKE_" + lang + "_COMPILER").value_or("");
  if (compiler.empty()) return ShellRun{-1, "no " + lang + " compiler is set (CMAKE_" + lang + "_COMPILER)"};
  cmd = sh_quote(compiler);
  if (auto f = I.var(t, "CMAKE_" + lang + "_FLAGS"); f && !f->empty()) cmd += " " + *f;
  for (const std::string& f : o.flags) cmd += " " + f;
  for (const std::string& d : o.defs) cmd += " " + d;
  for (const std::string& src : o.srcs) cmd += " " + sh_quote(src);
  cmd += " -o " + sh_quote(exe);
  for (const std::string& x : o.link_opts) cmd += " " + x;
  for (const std::string& l : o.libs) cmd += " " + l;
  return run_shell(cmd);
}

std::string try_dir(Impl& I, Task& t, const std::string& bindir) {
  static int counter = 0;
  std::string dir = I.abs_path(I.var(t, "CMAKE_CURRENT_BINARY_DIR").value_or("."), bindir) + "/CMakeFiles/CMakeTmp/cmTC_" +
                    std::to_string(++counter);
  std::filesystem::create_directories(dir);
  return dir;
}

// A try_compile / try_run result is an internal cache entry, as in cmake (the Check* modules rely on it outliving their
// function scope).
void set_try_result(Impl& I, Task& t, const std::string& name, const std::string& value) {
  I.cache[name] = CacheEntry{value, "INTERNAL", "", {}};
  I.unset_var(t, name);
}

// COPY_FILE: the built program is also copied there (relative paths are in the current binary directory)
void try_copy(Impl& I, Task& t, const std::string& exe, const std::string& to) {
  std::error_code ec;
  std::string dest = I.abs_path(I.var(t, "CMAKE_CURRENT_BINARY_DIR").value_or("."), to);
  std::filesystem::create_directories(std::filesystem::path(dest).parent_path(), ec);
  std::filesystem::copy_file(exe, dest, std::filesystem::copy_options::overwrite_existing, ec);
}

void b_try_compile(Impl& I, Task& t, const Cmd&, Args& a) {
  need(a, 3, "try_compile");
  TryOpts o;
  std::string dir;
  if (a[1] == "SOURCE_FROM_VAR" || a[1] == "SOURCE_FROM_CONTENT" || a[1] == "SOURCE_FROM_FILE") {
    // try_compile(<result> SOURCE_FROM_VAR <name> <var> | SOURCE_FROM_CONTENT <name> <text> | SOURCE_FROM_FILE <name> <file>)
    need(a, 4, "try_compile");
    o = try_options(I, t, a, 4, "try_compile");
    std::string text;
    if (a[1] == "SOURCE_FROM_VAR") text = I.var(t, a[3]).value_or("");
    else if (a[1] == "SOURCE_FROM_CONTENT") text = a[3];
    else if (!read_text(I, I.abs_path(cur_source(I, t), a[3]), text)) err("try_compile cannot read " + a[3]);
    dir = try_dir(I, t, I.var(t, "CMAKE_CURRENT_BINARY_DIR").value_or("."));
    std::string file = dir + "/" + a[2];
    std::ofstream(file, std::ios::binary) << text;
    o.srcs.insert(o.srcs.begin(), file);
  } else {
    // SOURCES is itself a keyword section, so it is read with the others
    o = try_options(I, t, a, a[2] == "SOURCES" ? 2 : 3, "try_compile");
    if (a[2] != "SOURCES") o.srcs.insert(o.srcs.begin(), I.abs_path(cur_source(I, t), a[2]));
    dir = try_dir(I, t, a[1]);
  }
  ShellRun r = try_build(I, t, o, dir + "/cmTC_exe");
  bool ok = r.status == 0;
  if (ok && !o.copy_file.empty()) try_copy(I, t, dir + "/cmTC_exe", o.copy_file);
  set_try_result(I, t, a[0], ok ? "TRUE" : "FALSE");
  if (!o.out_var.empty()) I.set_var(t, o.out_var, r.out);
}

void b_try_run(Impl& I, Task& t, const Cmd&, Args& a) {
  need(a, 4, "try_run");
  // try_run(<run> <compile> [<bindir>] <srcfile> | SOURCES ... | SOURCE_FROM_VAR <name> <var> | ...)
  auto from = [](const std::string& x) { return x == "SOURCE_FROM_VAR" || x == "SOURCE_FROM_CONTENT" || x == "SOURCE_FROM_FILE"; };
  const std::size_t at = a[2] == "SOURCES" || from(a[2]) ? 2 : 3;
  const std::string bindir = at == 3 ? a[2] : I.var(t, "CMAKE_CURRENT_BINARY_DIR").value_or(".");
  TryOpts o;
  std::string dir;
  if (from(a[at])) {
    need(a, at + 3, "try_run");
    o = try_options(I, t, a, at + 3, "try_run");
    o.bindir = bindir;
    dir = try_dir(I, t, bindir);
    std::string text;
    if (a[at] == "SOURCE_FROM_VAR") text = I.var(t, a[at + 2]).value_or("");
    else if (a[at] == "SOURCE_FROM_CONTENT") text = a[at + 2];
    else if (!read_text(I, I.abs_path(cur_source(I, t), a[at + 2]), text)) err("try_run cannot read " + a[at + 2]);
    const std::string file = dir + "/" + a[at + 1];
    std::ofstream(file, std::ios::binary) << text;
    o.srcs.insert(o.srcs.begin(), file);
  } else {
    o = try_options(I, t, a, a[at] == "SOURCES" ? at : at + 1, "try_run");
    if (a[at] != "SOURCES") o.srcs.insert(o.srcs.begin(), I.abs_path(cur_source(I, t), a[at]));
    o.bindir = bindir;
    dir = try_dir(I, t, bindir);
  }
  std::string exe = dir + "/cmTC_exe";
  ShellRun c = try_build(I, t, o, exe);
  bool compiled = c.status == 0;
  if (compiled && !o.copy_file.empty()) try_copy(I, t, exe, o.copy_file);
  set_try_result(I, t, a[1], compiled ? "TRUE" : "FALSE");
  std::string run_out = c.out;
  std::string run_status;
  if (compiled) {
    std::string cmd = sh_quote(exe);
    for (const std::string& x : o.run_args) cmd += " " + x;
    ShellRun r = run_shell(cmd);
    run_status = std::to_string(r.status);
    run_out = r.out;
  }
  set_try_result(I, t, a[0], run_status);
  if (!o.run_out_var.empty()) I.set_var(t, o.run_out_var, run_out);
  if (!o.compile_out_var.empty()) I.set_var(t, o.compile_out_var, c.out);
  if (!o.out_var.empty()) I.set_var(t, o.out_var, run_out);
}

// export(TARGETS ... [NAMESPACE ns] FILE f): the build-tree export file (the file install(EXPORT) writes, for these targets).
// export(PACKAGE ...) registers nothing here.
void b_export(Impl& I, Task& t, const Cmd&, Args& a) {
  need(a, 1, "export");
  if (a[0] == "PACKAGE") return;
  if (a[0] != "TARGETS" && a[0] != "EXPORT") err("export given no EXPORT option");
  Impl::BuildExport be;
  std::string file;
  for (std::size_t k = 1; k < a.size(); ++k) {
    if (a[k] == "NAMESPACE" && k + 1 < a.size()) be.ns = a[++k];
    else if (a[k] == "FILE" && k + 1 < a.size()) file = a[++k];
    else if (a[0] == "EXPORT" && k == 1) be.set = a[k];
    else if (a[k] == "APPEND" || a[k] == "EXPORT_LINK_INTERFACE_LIBRARIES") {
    } else be.targets.push_back(a[k]);
  }
  if (file.empty() && !be.set.empty()) file = be.set + ".cmake";
  if (file.empty()) err("export TARGETS requires FILE");
  be.file = I.abs_path(I.var(t, "CMAKE_CURRENT_BINARY_DIR").value_or("."), file);
  I.build_exports.push_back(std::move(be));
}

// build_command(<var> [CONFIGURATION cfg] ...): the command that builds the project in the
// build tree. Ninja and Make generators use CMAKE_MAKE_PROGRAM; otherwise use `cmake --build`.
void b_build_command(Impl& I, Task& t, const Cmd&, Args& a) {
  need(a, 1, "build_command");
  std::string prog = I.var(t, "CMAKE_MAKE_PROGRAM").value_or("");
  I.set_var(t, a[0], prog.empty() ? std::string("cmake --build .") : prog);
}

void b_add_subdirectory(Impl& I, Task& t, const Cmd& c, Args& a) {
  need(a, 1, "add_subdirectory");
  Dir* parent = I.dir_of(t);
  std::string src = I.abs_path(parent->source, a[0]);
  std::string bin;
  if (a.size() > 1 && a[1] != "EXCLUDE_FROM_ALL" && a[1] != "SYSTEM") bin = I.abs_path(parent->binary, a[1]);
  else {
    if (src.compare(0, parent->source.size(), parent->source) != 0)
      err("not given a binary directory but the given source directory \"" + src + "\" is not a subdirectory of \"" + parent->source + "\".");
    bin = parent->binary + src.substr(parent->source.size());
  }
  for (auto& d : I.dirs)
    if (d->binary == bin) err("The binary directory\n\n    " + bin + "\n\n  is already used to build a source directory.");
  std::string e;
  CodeP code = I.load_file(src + "/CMakeLists.txt", e);
  if (!code) {
    if (e.compare(0, 11, "cannot read") != 0) err(e);
    err("given source \"" + a[0] + "\" which is not an existing directory.");
  }
  auto d = std::make_unique<Dir>();
  d->source = src;
  d->binary = bin;
  d->parent = parent;
  if (std::find(a.begin() + 1, a.end(), "EXCLUDE_FROM_ALL") != a.end() || parent->props.count("EXCLUDE_FROM_ALL"))
    d->props["EXCLUDE_FROM_ALL"] = "1";
  for (const char* p : {"INCLUDE_DIRECTORIES", "SYSTEM_INCLUDE_DIRECTORIES", "COMPILE_DEFINITIONS", "COMPILE_OPTIONS", "LINK_OPTIONS",
                        "LINK_DIRECTORIES"}) {
    auto it = parent->props.find(p);
    if (it != parent->props.end()) d->props[p] = it->second;
  }
  d->scope = I.new_layer(t.frames.back().scope, t.id, false);
  auto put = [&](const char* n, const std::string& v) { d->scope->vars[n] = Slot{Slot::Value, v, nullptr}; };
  put("CMAKE_CURRENT_SOURCE_DIR", src);
  put("CMAKE_CURRENT_BINARY_DIR", bin);
  Dir* raw = d.get();
  parent->subdirs.push_back(raw);
  I.dirs.push_back(std::move(d));
  enter_file(I, t, code, Frame::Directory, raw->scope, raw, src + "/CMakeLists.txt", c.line);
}

void b_cmake_language(Impl& I, Task& t, const Cmd& c, Args& a) {
  need(a, 1, "cmake_language");
  if (a[0] == "CALL") {
    need(a, 2, "cmake_language");
    std::string l = lower(a[1]);
    static const char* flow[] = {"if", "elseif", "else", "endif", "foreach", "endforeach", "while", "endwhile", "function",
                                 "endfunction", "macro", "endmacro", "block", "endblock", "break", "continue", "return"};
    for (const char* f : flow)
      if (l == f) err("invalid command specified: " + a[1]);
    std::string name = a[1];
    Args rest(a.begin() + 2, a.end());
    I.invoke(t, name, std::move(rest), c.line);
  } else if (a[0] == "EVAL") {
    if (a.size() < 2 || a[1] != "CODE") err("called with incorrect number of arguments");
    std::string code = join(a, 2, std::string::npos, " ");
    auto parsed = std::make_shared<Code>();
    std::string e;
    std::string file = t.cur_code ? t.cur_code->file : std::string("<eval>");
    if (!parse(code, file, *parsed, e)) err(e);
    for (Cmd& cmd : parsed->cmds) cmd.line = c.line;
    Frame f;
    f.kind = Frame::Macro;  // shares the scope; return() leaves the enclosing function, like CMake's EVAL
    f.end = static_cast<int>(parsed->cmds.size());
    f.code = parsed;
    f.scope = t.frames.back().scope;
    f.dir = I.dir_of(t);
    f.fn_name = t.frames.back().fn_name;
    t.frames.push_back(std::move(f));
  } else if (a[0] == "GET_MESSAGE_LOG_LEVEL") {
    need(a, 2, "cmake_language");
    I.set_var(t, a[1], "STATUS");
  } else {
    err("does not recognize sub-command " + a[0]);
  }
}

// ---- policies and project ------------------------------------------------------------------------------------------
// A policy the policy version ("<min>[...<max>]") reaches is NEW; a later one is unset. The version is kept in a variable,
// so per directory, and so is CMP0128 (how -std is chosen).
void policy_version(Impl& I, Task& t, const std::string& v) {
  const std::size_t dots = v.find("...");
  const std::string version = dots == std::string::npos ? v : v.substr(dots + 3);
  I.set_var(t, "__nfcast_policy_version", version);
  I.set_var(t, "__CMP0128", compare_versions(version, "3.22") >= 0 ? "NEW" : "OLD");
}

// The CMake version that introduced policy <number>, as `cmake --help-policy` says.
const char* policy_introduced(int number) {
  static const struct {
    int first;
    const char* version;
  } table[] = {{0, "2.6"},    {12, "2.8"},   {24, "3.0"},   {51, "3.1"},   {55, "3.2"},   {57, "3.3"},   {64, "3.4"},   {66, "3.7"},
               {67, "3.8"},   {68, "3.9"},   {70, "3.10"},  {72, "3.11"},  {73, "3.12"},  {76, "3.13"},  {82, "3.14"},  {89, "3.15"},
               {95, "3.16"},  {98, "3.17"},  {103, "3.18"}, {109, "3.19"}, {115, "3.20"}, {121, "3.21"}, {127, "3.22"}, {129, "3.23"},
               {130, "3.24"}, {140, "3.25"}, {143, "3.26"}, {144, "3.27"}, {152, "3.28"}};
  const char* out = table[0].version;
  for (const auto& row : table)
    if (number >= row.first) out = row.version;
  return out;
}

// cmake_policy(GET): what was SET, else CMAKE_POLICY_DEFAULT_<id>, else NEW if the policy version reaches it, else unset.
std::string policy_value(Impl& I, Task& t, const std::string& id) {
  if (auto it = I.policies.find(id); it != I.policies.end()) return it->second;
  if (std::optional<std::string> d = I.var(t, "CMAKE_POLICY_DEFAULT_" + id); d && (*d == "NEW" || *d == "OLD")) return *d;
  const std::string version = I.var(t, "__nfcast_policy_version").value_or("");
  if (version.empty() || id.size() != 7) return "";
  return compare_versions(version, policy_introduced(std::atoi(id.c_str() + 3))) >= 0 ? "NEW" : "";
}

void b_cmake_minimum_required(Impl& I, Task& t, const Cmd&, Args& a) {
  for (std::size_t k = 0; k + 1 < a.size(); ++k)
    if (a[k] == "VERSION") {
      std::string v = a[k + 1];
      std::size_t dots = v.find("...");
      std::string min = dots == std::string::npos ? v : v.substr(0, dots);
      I.set_var(t, "CMAKE_MINIMUM_REQUIRED_VERSION", min);
      policy_version(I, t, v);
      return;
    }
  err("cmake_minimum_required called with incorrect arguments");
}

void b_cmake_policy(Impl& I, Task& t, const Cmd&, Args& a) {
  need(a, 1, "cmake_policy");
  if (a[0] == "SET") {
    need(a, 3, "cmake_policy");
    I.policies[a[1]] = a[2];
    if (a[1] == "CMP0128") I.set_var(t, "__CMP0128", a[2]);
  } else if (a[0] == "VERSION" && a.size() > 1) {
    policy_version(I, t, a[1]);
  } else if (a[0] == "GET") {
    need(a, 3, "cmake_policy");
    I.set_var(t, a[2], policy_value(I, t, a[1]));
  } else if (a[0] == "PUSH") {
    I.policy_stack.push_back({I.policies, I.var(t, "__nfcast_policy_version"), I.var(t, "__CMP0128")});
  } else if (a[0] == "POP") {
    if (I.policy_stack.empty()) err("cmake_policy POP without matching PUSH");
    const Impl::PolicyScope saved = I.policy_stack.back();  // restored as saved: recomputing would undo a SET
    I.policy_stack.pop_back();
    I.policies = saved.set;
    for (const auto& [name, value] : {std::pair{"__nfcast_policy_version", &saved.version}, std::pair{"__CMP0128", &saved.cmp0128}}) {
      if (*value) I.set_var(t, name, **value);
      else I.unset_var(t, name);
    }
  } else if (a[0] != "VERSION" && a[0] != "GET_WARNING") {
    err("given unknown first argument \"" + a[0] + "\"");
  }
}

// CMAKE_SIZEOF_VOID_P and CMAKE_LIBRARY_ARCHITECTURE, set once a C or C++ language is enabled, as CMake does: the
// Debian/Ubuntu multiarch directory (lib/<arch>) when the host has it.
void enable_library_arch(Impl& I, Task& t, bool c_lang, bool cxx_lang) {
  // CMAKE_<LANG>_COMPILER_LOADED: the language is enabled (the Find modules test it)
  if (c_lang) I.set_var(t, "CMAKE_C_COMPILER_LOADED", "1");
  if (cxx_lang) I.set_var(t, "CMAKE_CXX_COMPILER_LOADED", "1");
  // only for an enabled language: GenerateExportHeader takes CMAKE_COMPILER_IS_GNUCC with no version for an old GCC
  if (c_lang && I.var(t, "CMAKE_C_COMPILER_ID").value_or("") == "GNU") I.set_var(t, "CMAKE_COMPILER_IS_GNUCC", "1");
  if (cxx_lang && I.var(t, "CMAKE_CXX_COMPILER_ID").value_or("") == "GNU") I.set_var(t, "CMAKE_COMPILER_IS_GNUCXX", "1");
  // the GLOBAL property ENABLED_LANGUAGES, which the Check* modules test
  std::string& enabled = I.global_props["ENABLED_LANGUAGES"];
  for (const char* lang : {"C", "CXX"}) {
    bool on = std::string(lang) == "C" ? c_lang : cxx_lang;
    if (!on) continue;
    bool have = false;
    for (const std::string& x : State::split_list(enabled))
      if (x == lang) have = true;
    if (!have) enabled += (enabled.empty() ? "" : ";") + std::string(lang);
  }
  // the compilers, as CMake defaults them when C or CXX is enabled (a cache entry: a -D value or a toolchain file's wins)
  if (!I.cache.count("CMAKE_C_COMPILER"))
    I.cache["CMAKE_C_COMPILER"] = CacheEntry{std::getenv("CC") ? std::getenv("CC") : "cc", "FILEPATH", "C compiler.", {}};
  if (!I.cache.count("CMAKE_CXX_COMPILER"))
    I.cache["CMAKE_CXX_COMPILER"] = CacheEntry{std::getenv("CXX") ? std::getenv("CXX") : "c++", "FILEPATH", "C++ compiler.", {}};
  I.set_var(t, "CMAKE_SIZEOF_VOID_P", std::to_string(sizeof(void*)));  // the host's pointer size, as CMake reports it
  const char* arch = nullptr;
#if defined(__linux__) && defined(__x86_64__)
  arch = "x86_64-linux-gnu";
#elif defined(__linux__) && defined(__aarch64__)
  arch = "aarch64-linux-gnu";
#elif defined(__linux__) && defined(__i386__)
  arch = "i386-linux-gnu";
#endif
#if defined(__linux__)
  struct stat st;
  if (arch && stat((std::string("/usr/lib/") + arch).c_str(), &st) == 0) I.set_var(t, "CMAKE_LIBRARY_ARCHITECTURE", arch);
#else
  (void)arch;
#endif
}

// ASM: the C compiler assembles (CMake's default), and projects compare the two variables to see that it does
void enable_asm(Impl& I, Task& t) {
  auto put = [&](const char* name, const std::string& v) {
    if (!I.cache.count(name)) I.cache[name] = CacheEntry{v, "INTERNAL", "ASM", {}};
  };
  put("CMAKE_ASM_COMPILER", I.var(t, "CMAKE_C_COMPILER").value_or("cc"));
  put("CMAKE_ASM_COMPILER_ARG1", I.var(t, "CMAKE_C_COMPILER_ARG1").value_or(""));
  put("CMAKE_ASM_COMPILER_ID", I.var(t, "CMAKE_C_COMPILER_ID").value_or(""));
  put("__ASM_ENABLED", "1");
}

void b_enable_language(Impl& I, Task& t, const Cmd&, Args& a) {
  for (const std::string& l : a) {
    if (l == "C" || l == "CXX") enable_library_arch(I, t, l == "C", l == "CXX");
    if (l == "ASM") enable_asm(I, t);
  }
}

void b_project(Impl& I, Task& t, const Cmd&, Args& a) {
  need(a, 1, "project");
  std::string name = a[0], version, desc, url;
  // the languages: the words after the name that are not keywords (LANGUAGES may precede them), C and CXX by default
  bool c_lang = false, cxx_lang = false, any_lang = false, asm_lang = false;
  for (std::size_t k = 1; k < a.size(); ++k) {
    if ((a[k] == "VERSION" || a[k] == "DESCRIPTION" || a[k] == "HOMEPAGE_URL") && k + 1 < a.size()) {
      if (a[k] == "VERSION") version = a[k + 1];
      else if (a[k] == "DESCRIPTION") desc = a[k + 1];
      else url = a[k + 1];
      ++k;
    } else if (a[k] == "LANGUAGES") {
    } else {
      any_lang = true;
      if (a[k] == "C") c_lang = true;
      if (a[k] == "CXX") cxx_lang = true;
      if (a[k] == "ASM") asm_lang = true;
    }
  }
  if (!any_lang) c_lang = cxx_lang = true;  // CMake enables C and CXX by default
  if (c_lang || cxx_lang) enable_library_arch(I, t, c_lang, cxx_lang);
  if (asm_lang) enable_asm(I, t);
  Dir* d = I.dir_of(t);
  bool top = d == I.top_dir;
  auto both = [&](const std::string& suffix, const std::string& v) {
    I.set_var(t, "PROJECT_" + suffix, v);
    I.set_var(t, name + "_" + suffix, v);
    if (top) I.set_var(t, "CMAKE_PROJECT_" + suffix, v);
  };
  I.set_var(t, "PROJECT_NAME", name);
  if (!I.var(t, "CMAKE_PROJECT_NAME") || top) I.set_var(t, "CMAKE_PROJECT_NAME", name);
  I.set_var(t, "PROJECT_SOURCE_DIR", d->source);
  I.set_var(t, "PROJECT_BINARY_DIR", d->binary);
  I.set_var(t, name + "_SOURCE_DIR", d->source);
  I.set_var(t, name + "_BINARY_DIR", d->binary);
  I.cache[name + "_SOURCE_DIR"] = CacheEntry{d->source, "STATIC", "Value Computed by CMake", {}};
  I.cache[name + "_BINARY_DIR"] = CacheEntry{d->binary, "STATIC", "Value Computed by CMake", {}};
  I.set_var(t, "PROJECT_IS_TOP_LEVEL", top ? "ON" : "OFF");
  I.set_var(t, name + "_IS_TOP_LEVEL", top ? "ON" : "OFF");
  std::vector<std::string> parts;
  {
    std::stringstream ss(version);
    std::string p;
    while (std::getline(ss, p, '.')) parts.push_back(p);
  }
  both("VERSION", version);
  const char* comp[] = {"VERSION_MAJOR", "VERSION_MINOR", "VERSION_PATCH", "VERSION_TWEAK"};
  for (std::size_t k = 0; k < 4; ++k) both(comp[k], k < parts.size() ? parts[k] : "");
  both("DESCRIPTION", desc);
  both("HOMEPAGE_URL", url);
}

// ---- properties -------------------------------------------------------------------------------------------------------
int scope_kw(const std::string& s) {
  static const char* names[] = {"GLOBAL", "DIRECTORY", "TARGET", "SOURCE", "TEST", "CACHE", "INSTALL", "VARIABLE"};
  for (int k = 0; k < 8; ++k)
    if (s == names[k]) return k;
  return -1;
}
enum { SG, SD, ST, SS, STE, SC, SI, SV };

Props* props_for(Impl& I, Task* t, int scope, const std::string& obj, Dir* dir, bool create) {
  switch (scope) {
    case SG: return &I.global_props;
    case SD: return &dir->props;
    case ST: {
      Target* tg = I.find_target(obj);
      if (!tg) err("could not find TARGET " + obj + ".  Perhaps it has not yet been created.");
      if (!tg->alias_of.empty()) err("can not be used on an ALIAS target.");
      return &tg->props;
    }
    case SS: {
      std::string p = I.source_path(t ? cur_source(I, *t) : dir->source, obj);
      if (!create && !dir->sources.count(p)) return nullptr;
      return &dir->sources[p];
    }
    case STE: {
      auto it = dir->tests.find(obj);
      if (it == dir->tests.end()) err("given TEST names that do not exist:\n\n    " + obj);
      return &it->second;
    }
    case SC: {
      auto it = I.cache.find(obj);
      if (it == I.cache.end()) err("could not find CACHE variable " + obj + ".  Perhaps it has not yet been created.");
      return &it->second.props;
    }
    case SI: return &I.install_props[obj];
  }
  return nullptr;
}

void set_prop_value(Props& p, const std::string& name, const std::vector<std::string>& vals, bool append, bool append_string) {
  std::string v = join(vals);
  auto it = p.find(name);
  if (append || append_string) {
    if (it == p.end()) {
      if (!v.empty() || append_string) p[name] = v;
      return;
    }
    if (v.empty()) return;
    it->second += (append && !it->second.empty() ? ";" : "") + v;
    return;
  }
  if (vals.empty()) {
    if (it != p.end()) p.erase(it);
    return;
  }
  p[name] = v;
}

void check_writable(int scope, const std::string& name) {
  if (scope == ST && (name == "NAME" || name == "TYPE" || name == "IMPORTED" || name == "ALIASED_TARGET" ||
                      name == "SOURCE_DIR" || name == "BINARY_DIR"))
    err(name + " property is read-only\n");
}

void apply_cache_prop(Impl& I, const std::string& entry, const std::string& name, Props& p) {
  CacheEntry& e = I.cache[entry];
  auto it = p.find(name);
  std::string v = it == p.end() ? "" : it->second;
  if (name == "VALUE") e.value = v;
  else if (name == "TYPE") e.type = v;
  else if (name == "HELPSTRING") e.doc = v;
}

void b_set_property(Impl& I, Task& t, const Cmd&, Args& a) {
  need(a, 1, "set_property");
  int scope = scope_kw(a[0]);
  if (scope < 0 || scope == SV) err("given invalid scope " + a[0] + ".  Valid scopes are GLOBAL, DIRECTORY, TARGET, SOURCE, INSTALL, TEST, CACHE.");
  std::vector<std::string> objs;
  std::vector<Dir*> dirs;
  bool append = false, append_string = false;
  std::string pname;
  std::vector<std::string> vals;
  int mode = 0;  // 0 objects, 1 DIRECTORY (source/test), 2 TARGET_DIRECTORY, 3 values
  bool have_prop = false;
  for (std::size_t k = 1; k < a.size(); ++k) {
    const std::string& s = a[k];
    if (mode == 3) {
      vals.push_back(s);
      continue;
    }
    if (s == "APPEND") append = true;
    else if (s == "APPEND_STRING") append_string = true;
    else if (s == "PROPERTY") {
      if (k + 1 >= a.size()) err("given PROPERTY option without a name");
      pname = a[++k];
      have_prop = true;
      mode = 3;
    } else if ((scope == SS || scope == STE) && s == "DIRECTORY") mode = 1;
    else if (scope == SS && s == "TARGET_DIRECTORY") mode = 2;
    else if (mode == 1) {
      Dir* d = I.find_dir(I.dir_of(t), s);
      if (!d) err("given non-existent DIRECTORY " + s);
      dirs.push_back(d);
    } else if (mode == 2) {
      Target* tg = I.find_target(s);
      if (!tg) err("given non-existent target for TARGET_DIRECTORY " + s);
      dirs.push_back(tg->dir);
    } else objs.push_back(s);
  }
  if (!have_prop) err("not given a PROPERTY <name> argument.");
  check_writable(scope, pname);
  if (dirs.empty()) dirs.push_back(I.dir_of(t));
  if (scope == SG) {
    if (!objs.empty()) err("given invalid GLOBAL scope arguments");
    set_prop_value(I.global_props, pname, vals, append, append_string);
  } else if (scope == SD) {
    if (objs.size() > 1) err("allows at most one name for DIRECTORY scope.");
    Dir* d = objs.empty() ? I.dir_of(t) : I.find_dir(I.dir_of(t), objs[0]);
    if (!d) err("DIRECTORY scope provided but requested directory was not found. This could be because the directory argument was invalid or, it is valid but has not been processed yet.");
    set_prop_value(d->props, pname, vals, append, append_string);
  } else {
    for (Dir* d : dirs)
      for (const std::string& o : objs) {
        Props* p = props_for(I, &t, scope, o, d, true);
        set_prop_value(*p, pname, vals, append, append_string);
        if (scope == SC) apply_cache_prop(I, o, pname, *p);
      }
  }
}

}  // namespace

bool Impl::inherited(int scope, const std::string& name) const {
  auto it = prop_defs.find(std::make_pair(scope, name));
  return it != prop_defs.end() && it->second.inherited;
}

std::optional<std::string> Impl::dir_prop(Dir* d, const std::string& name) {
  if (name == "SOURCE_DIR") return d->source;
  if (name == "BINARY_DIR") return d->binary;
  if (name == "PARENT_DIRECTORY") return d->parent ? d->parent->source : std::string();
  if (name == "SUBDIRECTORIES" || name == "BUILDSYSTEM_TARGETS") {
    std::vector<std::string> v;
    if (name == "SUBDIRECTORIES")
      for (Dir* s : d->subdirs) v.push_back(s->source);
    else
      for (Target* tg : d->targets)
        if (!tg->imported && tg->alias_of.empty()) v.push_back(tg->name);
    return join(v);
  }
  if (name == "VARIABLES" || name == "CACHE_VARIABLES" || name == "MACROS") {
    std::set<std::string> v;
    if (name == "VARIABLES") {
      for (Scope* s = d->scope.get(); s; s = s->parent.get())
        for (auto& kv : s->vars) v.insert(kv.first);
      for (auto& c : cache) v.insert(c.first);
    } else if (name == "CACHE_VARIABLES") {
      for (auto& c : cache) v.insert(c.first);
    } else {
      for (auto& f : functions)
        if (f.second.macro) v.insert(f.second.name);
    }
    return join(std::vector<std::string>(v.begin(), v.end()));
  }
  auto it = d->props.find(name);
  if (it != d->props.end()) return it->second;
  return std::nullopt;
}

std::optional<std::string> Impl::target_prop(Target* tg, const std::string& name) {
  if (!tg->alias_of.empty()) {
    if (name == "ALIASED_TARGET") return tg->alias_of;
    Target* real = find_target(tg->alias_of);
    if (!real) return std::nullopt;
    tg = real;
  }
  if (name == "NAME") return tg->name;
  if (name == "TYPE") return tg->type;
  if (name == "SOURCE_DIR") return tg->dir->source;
  if (name == "BINARY_DIR") return tg->dir->binary;
  if (name == "IMPORTED") return std::string(tg->imported ? "TRUE" : "FALSE");
  auto it = tg->props.find(name);
  if (it != tg->props.end()) return it->second;
  return std::nullopt;
}

std::optional<std::string> Impl::prop_get(int scope, Dir* d, const std::string& obj, const std::string& name, bool inherit) {
  auto from_dirs = [&](Dir* start) -> std::optional<std::string> {
    for (Dir* x = start; x; x = x->parent) {
      auto it = x->props.find(name);
      if (it != x->props.end()) return it->second;
    }
    auto g = global_props.find(name);
    if (g != global_props.end()) return g->second;
    return std::nullopt;
  };
  switch (scope) {
    case SG: {
      auto it = global_props.find(name);
      if (it != global_props.end()) return it->second;
      if (name == "COMMANDS" || name == "MACROS") {
        std::set<std::string> v;
        for (auto& f : functions)
          if (name == "COMMANDS" || f.second.macro) v.insert(lower(f.second.name));
        if (name == "COMMANDS") {
          for (auto& b : builtins) v.insert(b.first);
          for (auto& h : host_cmds) v.insert(h.first);
        }
        return join(std::vector<std::string>(v.begin(), v.end()));
      }
      if (name == "CMAKE_ROLE") return std::string("PROJECT");
      return std::nullopt;
    }
    case SD: {
      std::optional<std::string> v = dir_prop(d, name);
      if (v || !inherit || !inherited(SD, name)) return v;
      return from_dirs(d->parent);
    }
    case ST: {
      Target* tg = find_target(obj);
      if (!tg) throw CmdError{"could not find TARGET " + obj + ".  Perhaps it has not yet been created."};
      std::optional<std::string> v = target_prop(tg, name);
      if (v || !inherit || !inherited(ST, name)) return v;
      return from_dirs(tg->dir);
    }
    case SS: {
      auto it = d->sources.find(source_path(d->source, obj));
      if (it != d->sources.end()) {
        auto p = it->second.find(name);
        if (p != it->second.end()) return p->second;
      }
      if (!inherit || !inherited(SS, name)) return std::nullopt;
      return from_dirs(d);
    }
    case STE: {
      auto it = d->tests.find(obj);
      if (it == d->tests.end()) throw CmdError{"given TEST names that do not exist:\n\n    " + obj};
      auto p = it->second.find(name);
      if (p != it->second.end()) return p->second;
      if (!inherit || !inherited(STE, name)) return std::nullopt;
      return from_dirs(d);
    }
    case SC: {
      auto it = cache.find(obj);
      if (it == cache.end()) return std::nullopt;  // a read of a missing entry is not set, as in CMake
      if (name == "VALUE") return it->second.value;
      if (name == "TYPE") return it->second.type;
      if (name == "HELPSTRING") return it->second.doc;
      auto p = it->second.props.find(name);
      if (p != it->second.props.end()) return p->second;
      return std::nullopt;
    }
    case SI: {
      auto it = install_props.find(obj);
      if (it == install_props.end()) return std::nullopt;
      auto p = it->second.find(name);
      if (p != it->second.end()) return p->second;
      return std::nullopt;
    }
    case SV: {
      std::optional<std::string> v = current ? var(*current, name) : get(*top, name);
      if (v || !inherit || !inherited(SV, name)) return v;
      auto g = global_props.find(name);
      if (g != global_props.end()) return g->second;
      return std::nullopt;
    }
  }
  return std::nullopt;
}

namespace {

void b_get_property(Impl& I, Task& t, const Cmd&, Args& a) {
  need(a, 3, "get_property");
  const std::string& outv = a[0];
  int scope = scope_kw(a[1]);
  if (scope < 0) err("given invalid scope " + a[1] + ".  Valid scopes are GLOBAL, DIRECTORY, TARGET, SOURCE, INSTALL, TEST, CACHE, VARIABLE.");
  std::string obj;
  Dir* d = I.dir_of(t);
  std::string pname, what = "VALUE";
  bool have_prop = false;
  for (std::size_t k = 2; k < a.size(); ++k) {
    const std::string& s = a[k];
    if (s == "PROPERTY" && k + 1 < a.size()) {
      pname = a[++k];
      have_prop = true;
    } else if (s == "SET" || s == "DEFINED" || s == "BRIEF_DOCS" || s == "FULL_DOCS") what = s;
    else if ((scope == SS || scope == STE) && s == "DIRECTORY" && k + 1 < a.size()) {
      d = I.find_dir(I.dir_of(t), a[++k]);
      if (!d) err("given non-existent DIRECTORY " + a[k]);
    } else if (scope == SS && s == "TARGET_DIRECTORY" && k + 1 < a.size()) {
      Target* tg = I.find_target(a[++k]);
      if (!tg) err("given non-existent target for TARGET_DIRECTORY " + a[k]);
      d = tg->dir;
    } else if (obj.empty() && !have_prop) obj = s;
    else err("given invalid argument \"" + s + "\".");
  }
  if (!have_prop) err("not given a PROPERTY <name> argument.");
  if (scope == SD && !obj.empty()) {
    d = I.find_dir(I.dir_of(t), obj);
    if (!d) err("DIRECTORY scope provided but requested directory was not found. This could be because the directory argument was invalid or, it is valid but has not been processed yet.");
  }
  if (scope == SS) obj = I.abs_path(cur_source(I, t), obj);
  if (what == "DEFINED") {
    I.set_var(t, outv, I.prop_defs.count(std::make_pair(scope, pname)) ? "1" : "0");
    return;
  }
  if (what == "BRIEF_DOCS" || what == "FULL_DOCS") {
    auto it = I.prop_defs.find(std::make_pair(scope, pname));
    if (it == I.prop_defs.end()) I.set_var(t, outv, "NOTFOUND");
    else I.set_var(t, outv, what == "BRIEF_DOCS" ? it->second.brief : it->second.full);
    return;
  }
  std::optional<std::string> v = I.prop_get(scope, d, obj, pname, true);
  if (what == "SET") {
    I.set_var(t, outv, v ? "1" : "0");
    return;
  }
  if (v) I.set_var(t, outv, *v);
  else I.unset_var(t, outv);
}

void b_define_property(Impl& I, Task&, const Cmd&, Args& a) {
  need(a, 3, "define_property");
  std::string sc = a[0] == "CACHED_VARIABLE" ? "CACHE" : a[0];
  int scope = scope_kw(sc);
  if (scope < 0 || scope == SI) err("given invalid scope " + a[0] + ".  Valid scopes are GLOBAL, DIRECTORY, TARGET, SOURCE, TEST, VARIABLE, CACHED_VARIABLE.");
  PropDef def;
  std::string name;
  int mode = 0;
  for (std::size_t k = 1; k < a.size(); ++k) {
    const std::string& s = a[k];
    if (s == "PROPERTY" && k + 1 < a.size()) {
      name = a[++k];
      mode = 0;
    } else if (s == "INHERITED") {
      def.inherited = true;
      mode = 0;
    } else if (s == "BRIEF_DOCS") mode = 1;
    else if (s == "FULL_DOCS") mode = 2;
    else if (s == "INITIALIZE_FROM_VARIABLE" && k + 1 < a.size()) {
      def.init_var = a[++k];
      mode = 0;
    } else if (mode == 1) def.brief += (def.brief.empty() ? "" : ";") + s;
    else if (mode == 2) def.full += (def.full.empty() ? "" : ";") + s;
    else err("given invalid argument \"" + s + "\".");
  }
  if (name.empty()) err("not given a PROPERTY <name> argument.");
  if (!def.init_var.empty() && scope != ST) err("Scope " + a[0] + " does not support INITIALIZE_FROM_VARIABLE.");
  I.prop_defs[std::make_pair(scope, name)] = def;
}

void b_get_cmake_property(Impl& I, Task& t, const Cmd&, Args& a) {
  need(a, 2, "get_cmake_property");
  std::optional<std::string> v;
  if (a[1] == "VARIABLES" || a[1] == "CACHE_VARIABLES" || a[1] == "MACROS") {
    std::set<std::string> names;
    if (a[1] == "VARIABLES")
      for (Scope* s = I.scope_of(t); s; s = s->parent.get())
        for (auto& kv : s->vars)
          if (kv.second.kind != Slot::Unset) names.insert(kv.first);
    if (a[1] != "MACROS")
      for (auto& c : I.cache) names.insert(c.first);
    if (a[1] == "MACROS")
      for (auto& f : I.functions)
        if (f.second.macro) names.insert(f.second.name);
    v = join(std::vector<std::string>(names.begin(), names.end()));
  } else {
    v = I.prop_get(SG, nullptr, "", a[1], false);
  }
  I.set_var(t, a[0], v ? *v : "NOTFOUND");
}

void b_set_target_properties(Impl& I, Task&, const Cmd&, Args& a) {
  auto p = std::find(a.begin(), a.end(), "PROPERTIES");
  if (p == a.end() || (a.end() - p - 1) % 2 != 0 || p == a.begin()) err("called with incorrect number of arguments.");
  for (auto o = a.begin(); o != p; ++o) {
    Target* tg = I.find_target(*o);
    if (!tg) err("Can not find target to add properties to: " + *o);
    if (!tg->alias_of.empty()) err("can not be used on an ALIAS target.");
    for (auto k = p + 1; k != a.end(); k += 2) {
      check_writable(ST, *k);
      tg->props[*k] = *(k + 1);
    }
  }
}

void b_get_target_property(Impl& I, Task& t, const Cmd&, Args& a) {
  if (a.size() != 3) err("called with incorrect number of arguments");
  Target* tg = I.find_target(a[1]);
  if (!tg) err("get_target_property() called with non-existent target \"" + a[1] + "\".");
  std::optional<std::string> v = I.prop_get(ST, nullptr, a[1], a[2], true);
  I.set_var(t, a[0], v ? *v : a[0] + "-NOTFOUND");
}

void b_set_directory_properties(Impl& I, Task& t, const Cmd&, Args& a) {
  if (a.empty() || a[0] != "PROPERTIES" || (a.size() - 1) % 2 != 0) err("called with incorrect number of arguments.");
  for (std::size_t k = 1; k + 1 < a.size(); k += 2) I.dir_of(t)->props[a[k]] = a[k + 1];
}

void b_get_directory_property(Impl& I, Task& t, const Cmd&, Args& a) {
  need(a, 2, "get_directory_property");
  Dir* d = I.dir_of(t);
  std::size_t k = 1;
  if (a[1] == "DIRECTORY") {
    need(a, 4, "get_directory_property");
    d = I.find_dir(I.dir_of(t), a[2]);
    if (!d) err("DIRECTORY argument provided but requested directory not found. This could be because the directory argument was invalid or, it is valid but has not been processed yet.");
    k = 3;
  }
  if (a[k] == "DEFINITION") {
    need(a, k + 2, "get_directory_property");
    std::optional<std::string> v = I.get(*d->scope, a[k + 1]);
    I.set_var(t, a[0], v ? *v : "");
    return;
  }
  std::optional<std::string> v = I.prop_get(SD, d, "", a[k], true);
  I.set_var(t, a[0], v ? *v : "");
}

void b_set_source_files_properties(Impl& I, Task& t, const Cmd&, Args& a) {
  auto p = std::find(a.begin(), a.end(), "PROPERTIES");
  if (p == a.end() || (a.end() - p - 1) % 2 != 0) err("called with incorrect number of arguments.");
  std::vector<Dir*> dirs;
  std::vector<std::string> files;
  int mode = 0;
  for (auto o = a.begin(); o != p; ++o) {
    if (*o == "DIRECTORY") mode = 1;
    else if (*o == "TARGET_DIRECTORY") mode = 2;
    else if (mode == 1) {
      Dir* d = I.find_dir(I.dir_of(t), *o);
      if (!d) err("given non-existent DIRECTORY " + *o);
      dirs.push_back(d);
    } else if (mode == 2) {
      Target* tg = I.find_target(*o);
      if (!tg) err("given non-existent target for TARGET_DIRECTORY " + *o);
      dirs.push_back(tg->dir);
    } else files.push_back(*o);
  }
  if (dirs.empty()) dirs.push_back(I.dir_of(t));
  for (Dir* d : dirs)
    for (auto& f : files) {
      Props& pr = d->sources[I.source_path(cur_source(I, t), f)];
      for (auto k = p + 1; k != a.end(); k += 2) pr[*k] = *(k + 1);
    }
}

void b_get_source_file_property(Impl& I, Task& t, const Cmd&, Args& a) {
  need(a, 3, "get_source_file_property");
  Dir* d = I.dir_of(t);
  if (a.size() == 5 && a[2] == "DIRECTORY") d = I.find_dir(I.dir_of(t), a[3]);
  else if (a.size() == 5 && a[2] == "TARGET_DIRECTORY") {
    Target* tg = I.find_target(a[3]);
    d = tg ? tg->dir : nullptr;
  }
  if (!d) err("given non-existent DIRECTORY or TARGET_DIRECTORY");
  std::optional<std::string> v = I.prop_get(SS, d, I.abs_path(cur_source(I, t), a[1]), a.back(), true);
  I.set_var(t, a[0], v ? *v : "NOTFOUND");
}

void b_set_tests_properties(Impl& I, Task& t, const Cmd&, Args& a) {
  auto p = std::find(a.begin(), a.end(), "PROPERTIES");
  if (p == a.end() || (a.end() - p - 1) % 2 != 0) err("called with incorrect number of arguments.");
  Dir* d = I.dir_of(t);
  for (auto o = a.begin(); o != p; ++o) {
    auto it = d->tests.find(*o);
    if (it == d->tests.end()) err("Can not find test to add properties to: " + *o);
    for (auto k = p + 1; k != a.end(); k += 2) it->second[*k] = *(k + 1);
  }
}

// source_group() only sorts files in IDE project trees.
void b_source_group(Impl&, Task&, const Cmd&, Args&) {}

// target_precompile_headers(): the PRECOMPILE_HEADERS properties, which the generator turns into one header per target and
// language. REUSE_FROM names the target whose precompiled header this one takes.
void b_target_precompile_headers(Impl& I, Task& t, const Cmd&, Args& a) {
  need(a, 3, "target_precompile_headers");
  Target* tg = I.find_target(a[0]);
  if (!tg) err("Cannot specify precompile headers for target \"" + a[0] + "\" which is not built by this project.");
  if (a[1] == "REUSE_FROM") {
    if (!I.find_target(a[2])) err("REUSE_FROM target \"" + a[2] + "\" does not exist.");
    tg->props["PRECOMPILE_HEADERS_REUSE_FROM"] = a[2];
    return;
  }
  std::string scope;
  for (std::size_t k = 1; k < a.size(); ++k) {
    if (a[k] == "PUBLIC" || a[k] == "PRIVATE" || a[k] == "INTERFACE") {
      scope = a[k];
      continue;
    }
    if (scope.empty()) err("target_precompile_headers called with invalid arguments");
    std::string h = a[k];  // <name> and "name" stay as they are; a path is made absolute
    if (!h.empty() && h.front() != '<' && h.front() != '"' && h.compare(0, 2, "$<") != 0) h = I.abs_path(cur_source(I, t), h);
    auto add = [&](const char* prop) { tg->props[prop] += (tg->props[prop].empty() ? "" : ";") + h; };
    if (scope != "INTERFACE") add("PRECOMPILE_HEADERS");
    if (scope != "PRIVATE") add("INTERFACE_PRECOMPILE_HEADERS");
  }
}

// cmake_host_system_information(RESULT <var> QUERY <key>...): the keys that configure scripts ask for.
void b_cmake_host_system_information(Impl& I, Task& t, const Cmd&, Args& a) {
  need(a, 4, "cmake_host_system_information");
  if (a[0] != "RESULT" || a[2] != "QUERY") err("cmake_host_system_information: expected RESULT <variable> QUERY <key>...");
  std::string out;
  for (std::size_t k = 3; k < a.size(); ++k) {
    const std::string& q = a[k];
    std::string v;
#if defined(__unix__) || defined(__APPLE__)
    struct utsname u;
    bool have = uname(&u) == 0;
    if (q == "NUMBER_OF_LOGICAL_CORES" || q == "NUMBER_OF_PHYSICAL_CORES") v = std::to_string(sysconf(_SC_NPROCESSORS_ONLN));
    else if (q == "HOSTNAME" || q == "FQDN") v = have ? u.nodename : "";
    else if (q == "OS_NAME") v = have ? u.sysname : "";
    else if (q == "OS_RELEASE") v = have ? u.release : "";
    else if (q == "OS_VERSION") v = have ? u.version : "";
    else if (q == "OS_PLATFORM") v = have ? u.machine : "";
    else if (q == "TOTAL_PHYSICAL_MEMORY" || q == "AVAILABLE_PHYSICAL_MEMORY")
      v = std::to_string(static_cast<long long>(sysconf(q[0] == 'T' ? _SC_PHYS_PAGES : _SC_AVPHYS_PAGES)) * sysconf(_SC_PAGESIZE) >> 20);
    else
#endif
    if (q == "IS_64BIT") v = sizeof(void*) == 8 ? "1" : "0";
    else err("cmake_host_system_information does not recognize <key> " + q);
    out += (k > 3 ? ";" : "") + v;
  }
  I.set_var(t, a[1], out);
}

// file(DOWNLOAD <url> [<file>] [STATUS v] [LOG v] [EXPECTED_HASH ALGO=hex] ...): the host's curl fetches it (no network
// code of our own). The server's certificate is always checked, also where the script says TLS_VERIFY OFF.
void file_download(Impl& I, Task& t, Args& a) {
  need(a, 2, "file");
  const std::string url = a[1];
  std::string file, status_var, log_var, tool, expected, timeout;
  std::size_t k = 2;
  auto keyword = [](const std::string& x) {
    static const std::set<std::string> kw = {"STATUS", "LOG", "EXPECTED_HASH", "EXPECTED_MD5", "SHOW_PROGRESS", "TIMEOUT",
                                             "INACTIVITY_TIMEOUT", "TLS_VERIFY", "TLS_CAINFO", "HTTPHEADER", "USERPWD", "NETRC",
                                             "NETRC_FILE", "RANGE_START", "RANGE_END", "TLS_VERSION"};
    return kw.count(x) != 0;
  };
  if (k < a.size() && !keyword(a[k])) file = I.abs_path(I.var(t, "CMAKE_CURRENT_BINARY_DIR").value_or("."), a[k++]);
  for (; k < a.size(); ++k) {
    const std::string& s = a[k];
    if (s == "SHOW_PROGRESS") continue;
    if (!keyword(s) || k + 1 >= a.size()) err("file DOWNLOAD given unknown argument \"" + s + "\"");
    const std::string& v = a[++k];
    if (s == "STATUS") status_var = v;
    else if (s == "LOG") log_var = v;
    else if (s == "TIMEOUT") timeout = v;
    else if (s == "INACTIVITY_TIMEOUT" || s == "TLS_VERIFY" || s == "TLS_VERSION") continue;
    else if (s == "EXPECTED_MD5") tool = "md5sum", expected = lower(v);
    else if (s == "EXPECTED_HASH") {
      const std::size_t eq = v.find('=');
      const std::string algo = v.substr(0, eq);
      if (eq == std::string::npos || (algo != "MD5" && algo != "SHA1" && algo != "SHA224" && algo != "SHA256" && algo != "SHA384" && algo != "SHA512"))
        err("file DOWNLOAD given unsupported EXPECTED_HASH \"" + v + "\"");
      tool = lower(algo) + "sum";
      expected = lower(v.substr(eq + 1));
    } else err("file DOWNLOAD does not support " + s);
  }
  auto digest = [&](const std::string& path) {
    ShellRun r = run_shell(tool + " < " + sh_quote(path) + " | cut -d' ' -f1");
    while (!r.out.empty() && (r.out.back() == '\n' || r.out.back() == '\r')) r.out.pop_back();
    return r.out;
  };
  auto finish = [&](int code, const std::string& message) {
    if (!status_var.empty()) I.set_var(t, status_var, std::to_string(code) + ";\"" + message + "\"");
    else if (code != 0) err("file DOWNLOAD of " + url + " failed: " + message);
  };
  std::error_code ec;
  if (!file.empty() && !expected.empty() && std::filesystem::is_regular_file(file, ec) && digest(file) == expected) {
    finish(0, "returning early; file already exists with expected " + tool.substr(0, tool.size() - 3) + " hash");
    return;
  }
  std::string cmd = "curl -fsSL --proto =http,https,file --proto-redir =http,https";
  if (!timeout.empty()) cmd += " --max-time " + sh_quote(timeout);
  if (!file.empty()) cmd += " --create-dirs -o " + sh_quote(file);
  else cmd += " -o /dev/null";
  ShellRun r = run_shell(cmd + " -- " + sh_quote(url));
  while (!r.out.empty() && r.out.back() == '\n') r.out.pop_back();
  if (!log_var.empty()) I.set_var(t, log_var, r.out);
  if (r.status != 0) return finish(r.status, r.out);
  if (!expected.empty() && !file.empty()) {
    const std::string got = digest(file);
    if (got != expected) {
      std::remove(file.c_str());
      if (status_var.empty()) err("file DOWNLOAD HASH mismatch\n\n    for file: [" + file + "]\n      expected hash: [" + expected + "]\n        actual hash: [" + got + "]");
      return finish(1, "HASH mismatch");
    }
  }
  finish(0, "No error");
}

// file(COPY <file>... DESTINATION <dir> [FILES_MATCHING] [PATTERN <p> [EXCLUDE]]... [NO_SOURCE_PERMISSIONS]): a directory
// is copied with its contents (with a trailing slash, the contents only).
void file_copy(Impl& I, Task& t, Args& a) {
  namespace fs = std::filesystem;
  std::vector<std::string> items, include, exclude;
  std::string dest;
  bool matching = false;
  std::size_t k = 1;
  for (; k < a.size() && a[k] != "DESTINATION" && a[k] != "FILES_MATCHING" && a[k] != "PATTERN"; ++k) items.push_back(a[k]);
  for (; k < a.size(); ++k) {
    if (a[k] == "DESTINATION" && k + 1 < a.size()) dest = a[++k];
    else if (a[k] == "FILES_MATCHING") matching = true;
    else if (a[k] == "PATTERN" && k + 1 < a.size()) {
      std::string p = a[++k];
      if (k + 1 < a.size() && a[k + 1] == "EXCLUDE") { exclude.push_back(p); ++k; }
      else include.push_back(p);
    } else if (a[k] == "FOLLOW_SYMLINK_CHAIN" || a[k] == "NO_SOURCE_PERMISSIONS" || a[k] == "USE_SOURCE_PERMISSIONS") {
    } else err("file COPY option " + a[k] + " is not supported");
  }
  if (dest.empty()) err("file COPY given no DESTINATION");
  fs::path to = I.abs_path(I.var(t, "CMAKE_CURRENT_BINARY_DIR").value_or("."), dest);
  auto hit = [](const std::vector<std::string>& pats, const fs::path& p) {
#if defined(__unix__) || defined(__APPLE__)
    for (const std::string& x : pats)
      if (fnmatch(x.c_str(), p.filename().c_str(), 0) == 0) return true;
#endif
    return false;
  };
  std::error_code ec;
  std::function<void(const fs::path&, const fs::path&)> copy = [&](const fs::path& from, const fs::path& into) {
    if (hit(exclude, from)) return;
    if (fs::is_directory(from)) {
      if (!matching) fs::create_directories(into, ec);
      for (const auto& e : fs::directory_iterator(from)) copy(e.path(), into / e.path().filename());
      return;
    }
    if (matching && !hit(include, from)) return;
    fs::create_directories(into.parent_path(), ec);
    fs::copy_file(from, into, fs::copy_options::overwrite_existing, ec);
    if (ec) err("file COPY cannot copy \"" + from.string() + "\" to \"" + into.string() + "\": " + ec.message() + ".");
    fs::last_write_time(into, fs::last_write_time(from), ec);
  };
  for (const std::string& item : items) {
    std::string p = I.abs_path(cur_source(I, t), item);
    bool contents = !p.empty() && p.back() == '/';
    if (contents) p.pop_back();
    if (!fs::exists(p)) err("file COPY cannot find \"" + p + "\": No such file or directory.");
    copy(p, contents ? to : to / fs::path(p).filename());
  }
}

void b_get_test_property(Impl& I, Task& t, const Cmd&, Args& a) {
  need(a, 3, "get_test_property");
  Dir* d = I.dir_of(t);
  if (!d->tests.count(a[0])) {
    I.set_var(t, a.back(), "NOTFOUND");
    return;
  }
  std::optional<std::string> v = I.prop_get(STE, d, a[0], a[1], true);
  I.set_var(t, a.back(), v ? *v : "NOTFOUND");
}

// ---- targets ----------------------------------------------------------------------------------------------------------
const char* init_from_var[] = {"CXX_STANDARD", "CXX_STANDARD_REQUIRED", "CXX_EXTENSIONS", "C_STANDARD", "C_STANDARD_REQUIRED",
                               "C_EXTENSIONS", "CUDA_STANDARD", "CUDA_STANDARD_REQUIRED", "CUDA_EXTENSIONS",
                               "POSITION_INDEPENDENT_CODE", "C_VISIBILITY_PRESET", "CXX_VISIBILITY_PRESET",
                               "VISIBILITY_INLINES_HIDDEN", "RUNTIME_OUTPUT_DIRECTORY", "LIBRARY_OUTPUT_DIRECTORY",
                               "ARCHIVE_OUTPUT_DIRECTORY", "BUILD_RPATH", "INSTALL_RPATH", "SKIP_BUILD_RPATH", "BUILD_WITH_INSTALL_RPATH",
                               "INSTALL_RPATH_USE_LINK_PATH",
                               "INTERPROCEDURAL_OPTIMIZATION", "EXPORT_COMPILE_COMMANDS", "C_COMPILER_LAUNCHER",
                               "CXX_COMPILER_LAUNCHER", "UNITY_BUILD", "LINK_WHAT_YOU_USE", "CXX_CLANG_TIDY",
                               "DEBUG_POSTFIX", "MSVC_RUNTIME_LIBRARY"};

}  // namespace

Target* Impl::add_target(Task& t, const std::string& name, const std::string& type) {
  if (targets.count(name))
    throw CmdError{"cannot create target \"" + name + "\" because another target with the same name already exists.  The existing target is " +
                   lower(targets[name]->type) + " created in source directory \"" + targets[name]->dir->source + "\".  See documentation for policy CMP0002 for more details."};
  auto tg = std::make_unique<Target>();
  tg->name = name;
  tg->type = type;
  tg->dir = dir_of(t);
  if (tg->dir->props.count("EXCLUDE_FROM_ALL")) tg->props["EXCLUDE_FROM_ALL"] = "1";
  if (type != "INTERFACE_LIBRARY" && type != "UTILITY") {
    for (const char* p : {"INCLUDE_DIRECTORIES", "SYSTEM_INCLUDE_DIRECTORIES", "COMPILE_DEFINITIONS", "COMPILE_OPTIONS", "LINK_OPTIONS",
                          "LINK_DIRECTORIES"}) {
      auto it = tg->dir->props.find(p);
      if (it != tg->dir->props.end() && !it->second.empty()) tg->props[p] = it->second;
    }
    for (const char* p : init_from_var) {
      std::optional<std::string> v = var(t, std::string("CMAKE_") + p);
      if (v) tg->props[p] = *v;
    }
  }
  for (auto& d : prop_defs)
    if (d.first.first == ST && !d.second.init_var.empty()) {
      std::optional<std::string> v = var(t, d.second.init_var);
      if (v) tg->props[d.first.second] = *v;
    }
  Target* raw = tg.get();
  tg->dir->targets.push_back(raw);
  target_order.push_back(raw);
  targets[name] = std::move(tg);
  return raw;
}

namespace {

void add_sources(Impl& I, Task& t, Target* tg, const Args& a, std::size_t from) {
  std::vector<std::string> s;
  for (std::size_t k = from; k < a.size(); ++k) s.push_back(a[k]);
  if (!s.empty()) tg->props["SOURCES"] = join(s);
  (void)I;
  (void)t;
}

void b_add_executable(Impl& I, Task& t, const Cmd&, Args& a) {
  need(a, 1, "add_executable");
  if (a.size() >= 3 && a[1] == "ALIAS") {
    Target* real = I.find_target(a[2]);
    if (!real) err("cannot create ALIAS target \"" + a[0] + "\" because target \"" + a[2] + "\" does not already exist.");
    Target* tg = I.add_target(t, a[0], real->type);
    tg->alias_of = a[2];
    return;
  }
  if (a.size() >= 2 && a[1] == "IMPORTED") {
    I.add_target(t, a[0], "EXECUTABLE")->imported = true;
    return;
  }
  std::size_t k = 1;
  bool excl = false;
  while (k < a.size() && (a[k] == "WIN32" || a[k] == "MACOSX_BUNDLE" || a[k] == "EXCLUDE_FROM_ALL")) {
    if (a[k] == "EXCLUDE_FROM_ALL") excl = true;
    ++k;
  }
  Target* tg = I.add_target(t, a[0], "EXECUTABLE");
  if (excl) tg->props["EXCLUDE_FROM_ALL"] = "1";
  add_sources(I, t, tg, a, k);
}

void b_add_library(Impl& I, Task& t, const Cmd&, Args& a) {
  need(a, 1, "add_library");
  if (a.size() >= 3 && a[1] == "ALIAS") {
    Target* real = I.find_target(a[2]);
    if (!real) err("cannot create ALIAS target \"" + a[0] + "\" because target \"" + a[2] + "\" does not already exist.");
    Target* tg = I.add_target(t, a[0], real->type);
    tg->alias_of = a[2];
    return;
  }
  std::optional<std::string> shared = I.var(t, "BUILD_SHARED_LIBS");
  std::string type = shared && !is_off(*shared) ? "SHARED_LIBRARY" : "STATIC_LIBRARY";
  bool imported = false, excl = false;
  std::size_t k = 1;
  for (; k < a.size(); ++k) {
    const std::string& s = a[k];
    if (s == "STATIC") type = "STATIC_LIBRARY";
    else if (s == "SHARED") type = "SHARED_LIBRARY";
    else if (s == "MODULE") type = "MODULE_LIBRARY";
    else if (s == "OBJECT") type = "OBJECT_LIBRARY";
    else if (s == "INTERFACE") type = "INTERFACE_LIBRARY";
    else if (s == "UNKNOWN") type = "UNKNOWN_LIBRARY";
    else if (s == "IMPORTED") imported = true;
    else if (s == "EXCLUDE_FROM_ALL") excl = true;
    else if (s == "GLOBAL") {
    } else break;
  }
  Target* tg = I.add_target(t, a[0], type);
  tg->imported = imported;
  if (excl) tg->props["EXCLUDE_FROM_ALL"] = "1";
  add_sources(I, t, tg, a, k);
}

// The keywords of add_custom_command() and add_custom_target(); the values after each go to its list. Other keywords
// (ALL, SOURCES, VERBATIM, ...) are skipped with their values; ALL is noted by the caller.
void parse_custom(Args& a, std::size_t from, CustomCmd& c) {
  enum Key { None, Outputs, Deps, Byproducts, Cmd, Wd, Comment, Other } key = None;
  for (std::size_t i = from; i < a.size(); ++i) {
    const std::string& s = a[i];
    if (s == "OUTPUT") key = Outputs;
    else if (s == "DEPENDS") key = Deps;
    else if (s == "BYPRODUCTS") key = Byproducts;
    else if (s == "COMMAND") {
      c.commands.emplace_back();
      key = Cmd;
    } else if (s == "WORKING_DIRECTORY") key = Wd;
    else if (s == "COMMENT") key = Comment;
    else if (s == "VERBATIM" || s == "APPEND" || s == "USES_TERMINAL" || s == "COMMAND_EXPAND_LISTS" || s == "CODEGEN" ||
             s == "DEPFILE" || s == "MAIN_DEPENDENCY" || s == "JOB_POOL" || s == "IMPLICIT_DEPENDS" || s == "ALL" ||
             s == "SOURCES")
      key = Other;
    else switch (key) {
      case Outputs: c.outputs.push_back(s); break;
      case Deps: c.deps.push_back(s); break;
      case Byproducts: c.byproducts.push_back(s); break;
      case Cmd:
        if (c.commands.empty()) c.commands.emplace_back();
        c.commands.back().push_back(s);
        break;
      case Wd: c.wd = s; key = None; break;
      case Comment: c.comment = s; key = None; break;
      default: break;
    }
  }
}

void b_add_custom_target(Impl& I, Task& t, const Cmd&, Args& a) {
  need(a, 1, "add_custom_target");
  Target* tg = I.add_target(t, a[0], "UTILITY");
  bool all = false;
  for (std::size_t k = 1; k < a.size(); ++k)
    if (a[k] == "ALL") all = true;
  if (all) tg->props["__ALL"] = "1";
  std::vector<std::string> srcs;
  for (std::size_t k = 1; k < a.size(); ++k)
    if (a[k] == "SOURCES")
      for (++k; k < a.size(); ++k) srcs.push_back(a[k]);
  if (!srcs.empty()) tg->props["SOURCES"] = join(srcs);
  CustomCmd c;
  std::size_t from = a.size() > 1 && a[1] == "ALL" ? 2 : 1;
  static const std::set<std::string> keys = {"COMMAND", "DEPENDS", "BYPRODUCTS", "WORKING_DIRECTORY", "COMMENT", "JOB_POOL",
                                             "JOB_SERVER_AWARE", "VERBATIM", "USES_TERMINAL", "COMMAND_EXPAND_LISTS", "SOURCES"};
  Args spelled(a.begin() + static_cast<std::ptrdiff_t>(from), a.end());
  if (!spelled.empty() && !keys.count(spelled[0])) spelled.insert(spelled.begin(), "COMMAND");
  parse_custom(spelled, 0, c);
  if (!c.commands.empty() || !c.deps.empty() || !c.comment.empty()) tg->custom.push_back(std::move(c));
}

void b_add_custom_command(Impl& I, Task& t, const Cmd&, Args& a) {
  need(a, 1, "add_custom_command");
  CustomCmd c;
  if (a[0] == "TARGET") {
    need(a, 3, "add_custom_command");
    Target* tg = I.find_target(a[1]);
    if (!tg) err("TARGET \"" + a[1] + "\" was not created in this directory.");
    c.when = a[2];
    parse_custom(a, 3, c);
    tg->custom.push_back(std::move(c));
    return;
  }
  parse_custom(a, 0, c);
  if (c.outputs.empty()) err("add_custom_command called with no OUTPUT or TARGET");
  if (std::find(a.begin(), a.end(), "APPEND") != a.end()) {  // more commands and dependencies for the rule of that output
    Dir* d = I.dir_of(t);
    const std::string out = I.abs_path(d->binary, c.outputs[0]);
    for (CustomCmd& had : d->custom)
      if (had.when.empty() && !had.outputs.empty() && I.abs_path(d->binary, had.outputs[0]) == out) {
        for (auto& cmd : c.commands) had.commands.push_back(std::move(cmd));
        for (auto& dep : c.deps) had.deps.push_back(std::move(dep));
        return;
      }
    err("given APPEND option with output\n\n  " + out + "\n\n  which is not already a custom command output.");
  }
  I.dir_of(t)->custom.push_back(std::move(c));
}

void b_add_dependencies(Impl& I, Task& t, const Cmd&, Args& a) {
  need(a, 1, "add_dependencies");
  Target* tg = I.find_target(a[0]);
  if (!tg) err("The dependency target \"" + a[0] + "\" of target \"" + a[0] + "\" does not exist.");
  std::string& cur = tg->props["__DEPENDS"];
  for (std::size_t k = 1; k < a.size(); ++k) cur += (cur.empty() ? "" : ";") + a[k];
  (void)t;
}

// install(): the rules are recorded per directory, and generate_ninja writes their steps (the install target). The forms
// the generator does not write (EXPORT, SCRIPT, CODE, FILE_SET, ...) are recorded as unsupported and fail the generate step.
namespace {

bool is_install_group(const std::string& s) {
  return s == "ARCHIVE" || s == "LIBRARY" || s == "RUNTIME" || s == "OBJECTS" || s == "FRAMEWORK" || s == "BUNDLE" ||
         s == "PRIVATE_HEADER" || s == "PUBLIC_HEADER" || s == "RESOURCE" || s == "INCLUDES";
}

bool is_install_keyword(const std::string& s) {
  return s == "DESTINATION" || s == "PERMISSIONS" || s == "CONFIGURATIONS" || s == "COMPONENT" ||
         s == "NAMELINK_COMPONENT" || s == "NAMELINK_ONLY" || s == "NAMELINK_SKIP" || s == "OPTIONAL" ||
         s == "EXCLUDE_FROM_ALL" || s == "FILE_SET" || s == "EXPORT" || s == "RUNTIME_DEPENDENCY_SET" ||
         s == "FILES_MATCHING" || s == "PATTERN" || s == "REGEX" || s == "EXCLUDE" || s == "MESSAGE_NEVER" ||
         s == "USE_SOURCE_PERMISSIONS" || s == "FILE_PERMISSIONS" || s == "DIRECTORY_PERMISSIONS" || s == "RENAME" ||
         is_install_group(s);
}

// The values after the keyword before a[k], up to the next keyword; returns the index of that keyword.
std::size_t install_values(const Args& a, std::size_t k, std::vector<std::string>& out) {
  for (; k < a.size() && !is_install_keyword(a[k]); ++k) out.push_back(a[k]);
  return k;
}

struct InstallOpts {
  std::string destination;
  bool has_destination = false;
  std::vector<std::string> permissions, configs;
  std::string component;
  bool exclude = false, optional = false;
  bool files_matching = false;
  std::vector<std::string> include_patterns, exclude_patterns, include_regexes, exclude_regexes;
  std::string rename;
};

// The options of one install() group, read from a[k] on (k is the first option); returns the index after them.
std::size_t install_options(const Args& a, std::size_t k, InstallOpts& o, bool& source_perms, std::string& why) {
  while (k < a.size()) {
    const std::string& s = a[k];
    if (s == "DESTINATION" || s == "COMPONENT" || s == "NAMELINK_COMPONENT") {
      if (k + 1 >= a.size()) err("install given no " + s + " value.");
      if (s == "DESTINATION") { o.destination = a[k + 1]; o.has_destination = true; }
      if (s == "COMPONENT") o.component = a[k + 1];
      k += 2;
    } else if (s == "PERMISSIONS" || s == "CONFIGURATIONS") {
      std::vector<std::string> list;
      k = install_values(a, k + 1, list);
      (s == "PERMISSIONS" ? o.permissions : o.configs) = list;
    } else if (s == "EXCLUDE_FROM_ALL") { o.exclude = true; ++k; }
    else if (s == "OPTIONAL") { o.optional = true; ++k; }
    else if (s == "USE_SOURCE_PERMISSIONS") { source_perms = true; ++k; }
    else if (s == "NAMELINK_SKIP" || s == "MESSAGE_NEVER") { ++k; }
    else if (s == "FILES_MATCHING") { o.files_matching = true; ++k; }
    else if (s == "PATTERN" && k + 1 < a.size()) {  // PATTERN p [EXCLUDE]
      bool ex = k + 2 < a.size() && a[k + 2] == "EXCLUDE";
      (ex ? o.exclude_patterns : o.include_patterns).push_back(a[k + 1]);
      k += ex ? 3 : 2;
    }
    else if (s == "REGEX" && k + 1 < a.size()) {  // REGEX r [EXCLUDE]
      bool ex = k + 2 < a.size() && a[k + 2] == "EXCLUDE";
      (ex ? o.exclude_regexes : o.include_regexes).push_back(a[k + 1]);
      k += ex ? 3 : 2;
    }
    else if (s == "RENAME" && k + 1 < a.size()) { o.rename = a[k + 1]; k += 2; }
    else if (s == "NAMELINK_ONLY" || s == "FILE_PERMISSIONS" || s == "DIRECTORY_PERMISSIONS" || s == "RENAME" ||
             s == "PATTERN" || s == "EXCLUDE") {
      if (why.empty()) why = s;
      std::vector<std::string> skipped;
      k = install_values(a, k + 1, skipped);
    } else {
      break;
    }
  }
  return k;
}

}  // namespace

void b_install(Impl& I, Task& t, const Cmd&, Args& a) {
  if (a.empty()) err("install called with incorrect number of arguments");
  Dir* d = I.dir_of(t);
  const std::string mode = a[0];
  if (mode == "TARGETS") {
    std::vector<std::string> targets;
    std::size_t k = install_values(a, 1, targets);
    if (targets.empty()) err("install TARGETS given no targets or arguments.");
    InstallOpts common;
    bool src_perms = false;
    std::string why;
    std::vector<std::string> named;  // the artifact groups given, in order
    std::map<std::string, InstallOpts> groups;
    std::string group;  // the current group ("": the options before any group)
    std::string export_name;  // EXPORT name: the export set the targets belong to
    while (k < a.size()) {
      const std::string& s = a[k];
      if (is_install_group(s)) {
        group = s;
        ++k;
        if (s == "INCLUDES") {  // INCLUDES DESTINATION dir...: what the installed target's users include
          if (k < a.size() && a[k] == "DESTINATION") {
            std::vector<std::string> dirs;
            k = install_values(a, k + 1, dirs);
            for (const std::string& name : targets)
              if (Target* tg = I.find_target(name))
                for (const std::string& dir : dirs) {
                  std::string& p = tg->props["INTERFACE_INCLUDE_DIRECTORIES"];
                  p += (p.empty() ? "" : ";") + ("$<INSTALL_INTERFACE:" + dir + ">");
                }
          }
          group.clear();
          continue;
        }
        if (!groups.count(s)) { groups[s]; named.push_back(s); }
        continue;
      }
      if (s == "EXPORT" && k + 1 < a.size()) {
        export_name = a[k + 1];
        k += 2;
        continue;
      }
      if (s == "FILE_SET" && k + 1 < a.size()) {  // FILE_SET <name> [DESTINATION d] ...: a group of its own
        group = "FILE_SET:" + a[k + 1];
        k += 2;
        if (!groups.count(group)) { groups[group]; named.push_back(group); }
        continue;
      }
      if (s == "RUNTIME_DEPENDENCY_SET" || s == "NAMELINK_ONLY") {
        if (why.empty()) why = s;
        std::vector<std::string> skipped;
        k = install_values(a, k + 1, skipped);
        continue;
      }
      InstallOpts& o = group.empty() ? common : groups[group];
      std::size_t next = install_options(a, k, o, src_perms, why);
      if (next == k) err("install TARGETS given unknown argument \"" + s + "\"");
      k = next;
    }
    if (!why.empty()) {
      InstallRule r;
      r.unsupported = "install(TARGETS) with " + why + " is not generated by the Ninja generator";
      d->install.push_back(r);
      return;
    }
    // a file set alone leaves the artifacts their defaults
    if (std::all_of(named.begin(), named.end(), [](const std::string& g) { return g.compare(0, 9, "FILE_SET:") == 0; }))
      for (const char* g : {"RUNTIME", "LIBRARY", "ARCHIVE"}) named.push_back(g);
    for (const std::string& g : named) {
      InstallOpts o = groups.count(g) ? groups[g] : InstallOpts();
      if (!o.has_destination) { o.destination = common.destination; o.has_destination = common.has_destination; }
      if (o.permissions.empty()) o.permissions = common.permissions;
      if (o.configs.empty()) o.configs = common.configs;
      if (o.component.empty()) o.component = common.component;
      o.exclude = o.exclude || common.exclude;
      o.optional = o.optional || common.optional;
      if (!o.has_destination) {  // as CMake: the default directory of the artifact type
        o.destination = g == "RUNTIME" ? "bin" : g == "PUBLIC_HEADER" || g == "PRIVATE_HEADER" || g.compare(0, 9, "FILE_SET:") == 0 ? "include" : "lib";
        o.has_destination = true;
      }
      // BUNDLE and FRAMEWORK are Apple-only artifacts: elsewhere CMake installs nothing for them
      if ((g == "BUNDLE" || g == "FRAMEWORK") && I.var(t, "CMAKE_SYSTEM_NAME").value_or("") != "Darwin") continue;
      if (g.compare(0, 9, "FILE_SET:") == 0)  // what the installed target's users include
        for (const std::string& name : targets)
          if (Target* tg = I.find_target(name)) {
            std::string& p = tg->props["INTERFACE_INCLUDE_DIRECTORIES"];
            p += (p.empty() ? "" : ";") + ("$<INSTALL_INTERFACE:" + o.destination + ">");
          }
      if (g != "RUNTIME" && g != "LIBRARY" && g != "ARCHIVE" && g != "PUBLIC_HEADER" && g != "PRIVATE_HEADER" && g != "OBJECTS" &&
          g.compare(0, 9, "FILE_SET:") != 0) {
        InstallRule r;
        r.unsupported = "install(TARGETS) " + g + " is not generated by the Ninja generator";
        d->install.push_back(r);
        continue;
      }
      for (const std::string& name : targets) {
        InstallRule r;
        r.kind = "TARGET";
        r.item = name;
        r.artifact = g;
        r.destination = o.destination;
        r.permissions = o.permissions;
        r.configs = o.configs;
        r.component = o.component.empty() ? "Unspecified" : o.component;
        r.exclude_from_all = o.exclude;
        r.optional = o.optional;
        r.export_name = export_name;
        d->install.push_back(r);
      }
    }
    return;
  }
  if (mode == "EXPORT") {
    // install(EXPORT <name> DESTINATION d [NAMESPACE ns] [FILE f] [COMPONENT c]): generate_ninja writes the file
    if (a.size() < 2) err("install(EXPORT) given no export name");
    InstallRule r;
    r.kind = "EXPORT";
    r.item = a[1];
    InstallOpts o;
    for (std::size_t k = 2; k < a.size();) {
      if (a[k] == "NAMESPACE" && k + 1 < a.size()) { r.export_namespace = a[k + 1]; k += 2; }
      else if (a[k] == "FILE" && k + 1 < a.size()) { r.export_file = a[k + 1]; k += 2; }
      else if (a[k] == "DESTINATION" && k + 1 < a.size()) { o.destination = a[k + 1]; o.has_destination = true; k += 2; }
      else if (a[k] == "COMPONENT" && k + 1 < a.size()) { o.component = a[k + 1]; k += 2; }
      else if (a[k] == "EXPORT_LINK_INTERFACE_LIBRARIES" || a[k] == "CXX_MODULES_DIRECTORY") { ++k; }
      else err("install(EXPORT) given unknown argument \"" + a[k] + "\"");
    }
    if (!o.has_destination) err("install(EXPORT \"" + r.item + "\") given no DESTINATION");
    if (r.export_file.empty()) r.export_file = r.item + ".cmake";
    r.destination = o.destination;
    r.component = o.component.empty() ? "Unspecified" : o.component;
    d->install.push_back(r);
    return;
  }
  if (mode == "FILES" || mode == "PROGRAMS" || mode == "DIRECTORY") {
    std::vector<std::string> items;
    InstallOpts o;
    bool src_perms = false;
    std::string why;
    std::size_t k = 1;
    for (; k < a.size() && !is_install_keyword(a[k]) && a[k] != "TYPE"; ++k) items.push_back(a[k]);
    std::string type;
    if (k + 1 < a.size() && a[k] == "TYPE") {
      type = a[k + 1];
      k += 2;
    }
    k = install_options(a, k, o, src_perms, why);
    if (!type.empty()) {  // the GNUInstallDirs variable of the type, else its default
      static const std::map<std::string, std::string> dirs = {
          {"BIN", "bin"}, {"SBIN", "sbin"}, {"LIB", "lib"}, {"INCLUDE", "include"}, {"SYSCONF", "etc"},
          {"SHAREDSTATE", "com"}, {"LOCALSTATE", "var"}, {"RUNSTATE", "var/run"}, {"DATA", "share"},
          {"INFO", "share/info"}, {"LOCALE", "share/locale"}, {"MAN", "share/man"}, {"DOC", "share/doc"},
          {"LIBEXEC", "libexec"}};
      auto it = dirs.find(type);
      if (it == dirs.end()) err("install " + mode + " given non-type \"" + type + "\" with TYPE argument.");
      if (o.has_destination) err("install " + mode + " given both TYPE and DESTINATION arguments.  You may only specify one.");
      std::string dir = I.var(t, "CMAKE_INSTALL_" + type + "DIR").value_or("");
      o.destination = dir.empty() ? it->second : dir;
      o.has_destination = true;
    }
    if (k < a.size()) err("install " + mode + " given unknown argument \"" + a[k] + "\"");
    if (!o.has_destination) err("install " + mode + " given no DESTINATION");
    if (!o.rename.empty() && (mode == "DIRECTORY" || items.size() != 1))
      err("install " + mode + " option RENAME may be used only with a single file.");
    if (!why.empty()) {
      InstallRule r;
      r.unsupported = "install(" + mode + ") with " + why + " is not generated by the Ninja generator";
      d->install.push_back(r);
      return;
    }
    for (const std::string& f : items) {
      InstallRule r;
      r.kind = mode == "FILES" ? "FILE" : mode == "PROGRAMS" ? "PROGRAM" : "DIRECTORY";
      r.item = I.abs_path(d->source, f);
      // install(DIRECTORY dir/): the contents of dir, not dir itself; the trailing slash marks that form
      if (mode == "DIRECTORY" && !f.empty() && f.back() == '/' && r.item.back() != '/') r.item += '/';
      r.destination = o.destination;
      r.permissions = o.permissions;
      r.configs = o.configs;
      r.component = o.component.empty() ? "Unspecified" : o.component;
      r.exclude_from_all = o.exclude;
      r.optional = o.optional;
      r.source_permissions = src_perms;
      r.rename = o.rename;
      r.files_matching = o.files_matching;
      r.include_patterns = o.include_patterns;
      r.exclude_patterns = o.exclude_patterns;
      r.include_regexes = o.include_regexes;
      r.exclude_regexes = o.exclude_regexes;
      d->install.push_back(r);
    }
    return;
  }
  if (mode == "CODE" || mode == "SCRIPT") {
    // install(CODE "text") is written to a script under the binary directory at generate; install(SCRIPT f) names
    // a file. Both run with `cmake -P` when the install runs, with the prefix, configuration and component set.
    if (a.size() < 2) err("install " + mode + " given no argument");
    std::vector<std::string> rest;
    for (std::size_t k = 2; k < a.size(); ++k)
      if (a[k] != "ALL_COMPONENTS") rest.push_back(a[k]);
    InstallOpts o;
    bool src_perms = false;
    std::string why;
    std::size_t k = install_options(rest, 0, o, src_perms, why);
    if (k < rest.size()) err("install " + mode + " given unknown argument \"" + rest[k] + "\"");
    InstallRule r;
    r.kind = mode;
    r.component = o.component.empty() ? "Unspecified" : o.component;
    r.configs = o.configs;
    r.exclude_from_all = o.exclude;
    if (mode == "CODE") {
      r.code = a[1];
      r.item = d->binary + "/CMakeFiles/InstallCode" + std::to_string(d->install.size()) + ".cmake";
    } else {
      r.item = I.abs_path(d->source, a[1]);
    }
    d->install.push_back(r);
    return;
  }
  // the rest (the forms with no generator support): recorded, and the generate step fails with them
  InstallRule r;
  r.unsupported = "install(" + mode + ") is not generated by the Ninja generator";
  d->install.push_back(r);
}

void b_enable_testing(Impl& I, Task& t, const Cmd&, Args&) { I.set_var(t, "CMAKE_TESTING_ENABLED", "1"); }

void b_add_test(Impl& I, Task& t, const Cmd&, Args& a) {
  need(a, 2, "add_test");
  std::string name, wd;
  std::vector<std::string> cmd, configs;
  bool expand = false;
  const bool named = a[0] == "NAME";
  if (named) {
    name = a[1];
    std::vector<std::string>* into = nullptr;
    for (std::size_t k = 2; k < a.size(); ++k) {
      if (a[k] == "COMMAND") into = &cmd;
      else if (a[k] == "CONFIGURATIONS") into = &configs;
      else if (a[k] == "WORKING_DIRECTORY" && k + 1 < a.size()) wd = a[++k], into = nullptr;
      else if (a[k] == "COMMAND_EXPAND_LISTS") expand = true, into = nullptr;
      else if (into) into->push_back(a[k]);
    }
  } else {
    name = a[0];
    cmd.assign(a.begin() + 1, a.end());
  }
  Dir* d = I.dir_of(t);
  if (!d->tests.count(name)) d->test_order.push_back(name);
  Props& p = d->tests[name];
  std::string joined;  // \x1f keeps empty arguments and the semicolons inside one
  for (std::size_t k = 0; k < cmd.size(); ++k) joined += (k ? "\x1f" : "") + cmd[k];
  p["__COMMAND"] = joined;
  if (named) p["__NAMED"] = "1";
  if (expand) p["__EXPAND_LISTS"] = "1";
  if (!configs.empty()) p["__CONFIGURATIONS"] = join(configs);
  if (!wd.empty()) p["WORKING_DIRECTORY"] = wd;
}

// An include directory as CMake writes it: a relative one follows the source directory, its "." and ".." kept.
std::string include_path(const std::string& base, const std::string& p) {
  return p.empty() || p[0] == '/' ? p : base + "/" + p;
}

// target_* commands: keyword sections (PRIVATE / PUBLIC / INTERFACE) to the property and its INTERFACE_ twin.
void usage(Impl& I, Task& t, Args& a, const char* prop, bool paths, bool strip_d, const char* what) {
  need(a, 1, what);
  Target* tg = I.find_target(a[0]);
  if (!tg) err("Cannot specify " + std::string(what + 7) + " for target \"" + a[0] + "\" which is not built by this project.");
  if (!tg->alias_of.empty()) err("can not be used on an ALIAS target.");
  std::string iface = std::string("INTERFACE_") + prop;
  bool before = false, system = false;
  std::size_t k = 1;
  while (k < a.size() && (a[k] == "BEFORE" || a[k] == "AFTER" || a[k] == "SYSTEM")) {
    if (a[k] == "BEFORE") before = true;
    if (a[k] == "SYSTEM") system = true;
    ++k;
  }
  std::string mode;
  for (; k < a.size(); ++k) {
    const std::string& s = a[k];
    if (s == "PRIVATE" || s == "PUBLIC" || s == "INTERFACE") {
      mode = s;
      continue;
    }
    if (mode.empty()) err(std::string(what) + " called with invalid arguments");
    std::string v = s;
    if (strip_d && v.compare(0, 2, "-D") == 0) v = v.substr(2);
    if (strip_d && v.empty()) continue;
    if (paths && v.compare(0, 2, "$<") != 0) v = std::string(what) == "target_include_directories" ? include_path(cur_source(I, t), v) : I.abs_path(cur_source(I, t), v);
    if (system) {  // the generator writes these with -isystem
      auto mark = [&](const char* p) { tg->props[p] += (tg->props[p].empty() ? "" : ";") + v; };
      if (mode != "INTERFACE") mark("SYSTEM_INCLUDE_DIRECTORIES");
      if (mode != "PRIVATE") mark("INTERFACE_SYSTEM_INCLUDE_DIRECTORIES");
    }
    // A source added from the target's own directory keeps its name (CMP0076): a relative one may be what a custom
    // command there generates.
    const bool own_source = std::string(prop) == "SOURCES" && tg->dir == I.dir_of(t) && s.compare(0, 2, "$<") != 0;
    auto add = [&](const std::string& p) {
      const std::string& item = own_source && p == prop ? s : v;
      std::string& cur = tg->props[p];
      if (cur.empty()) cur = item;
      else if (before) cur = item + ";" + cur;
      else cur += ";" + item;
    };
    if (mode != "INTERFACE") {
      // (target_sources also takes PRIVATE there, for what an IDE shows)
      if (tg->type == "INTERFACE_LIBRARY" && !(mode == "PRIVATE" && std::string(prop) == "SOURCES"))
        err("INTERFACE library can only be used with the INTERFACE keyword of " + std::string(what) + " and the PUBLIC keyword is not allowed.");
      add(prop);
    }
    if (mode != "PRIVATE") add(iface);
  }
}

void b_target_include_directories(Impl& I, Task& t, const Cmd&, Args& a) { usage(I, t, a, "INCLUDE_DIRECTORIES", true, false, "target_include_directories"); }
void b_target_compile_definitions(Impl& I, Task& t, const Cmd&, Args& a) { usage(I, t, a, "COMPILE_DEFINITIONS", false, true, "target_compile_definitions"); }
void b_target_compile_options(Impl& I, Task& t, const Cmd&, Args& a) { usage(I, t, a, "COMPILE_OPTIONS", false, false, "target_compile_options"); }
void b_target_compile_features(Impl& I, Task& t, const Cmd&, Args& a) { usage(I, t, a, "COMPILE_FEATURES", false, false, "target_compile_features"); }
void b_target_link_options(Impl& I, Task& t, const Cmd&, Args& a) { usage(I, t, a, "LINK_OPTIONS", false, false, "target_link_options"); }
void b_target_link_directories(Impl& I, Task& t, const Cmd&, Args& a) { usage(I, t, a, "LINK_DIRECTORIES", true, false, "target_link_directories"); }
void b_target_sources(Impl& I, Task& t, const Cmd&, Args& a) {
  // FILE_SET HEADERS: the base directories are include directories, and the files are what install() copies
  Args plain;
  std::string mode;
  for (std::size_t k = 0; k < a.size(); ++k) {
    if (a[k] == "PRIVATE" || a[k] == "PUBLIC" || a[k] == "INTERFACE") mode = a[k];
    if (a[k] != "FILE_SET" || k + 1 >= a.size()) {
      plain.push_back(a[k]);
      continue;
    }
    need(a, 1, "target_sources");
    Target* tg = I.find_target(a[0]);
    if (!tg) err("Cannot specify sources for target \"" + a[0] + "\" which is not built by this project.");
    const std::string set = a[++k];
    std::string type = set, section;
    std::vector<std::string> bases, files;
    for (++k; k < a.size() && a[k] != "PRIVATE" && a[k] != "PUBLIC" && a[k] != "INTERFACE" && a[k] != "FILE_SET"; ++k) {
      if (a[k] == "TYPE" || a[k] == "BASE_DIRS" || a[k] == "FILES") section = a[k];
      else if (section == "TYPE") type = a[k];
      else if (section == "BASE_DIRS") bases.push_back(I.source_path(cur_source(I, t), a[k]));
      else if (section == "FILES") files.push_back(I.source_path(cur_source(I, t), a[k]));
      else err("target_sources FILE_SET given unknown argument \"" + a[k] + "\"");
    }
    --k;
    if (type != "HEADERS") err("target_sources FILE_SET of type " + type + " is not supported");
    if (bases.empty()) bases.push_back(cur_source(I, t));
    auto add = [&](const std::string& p, const std::string& v) {
      std::string& cur = tg->props[p];
      cur += (cur.empty() ? "" : ";") + v;
    };
    for (const std::string& f : files) add("__FILE_SET_FILES_" + set, f);
    for (const std::string& b : bases) {
      add("__FILE_SET_BASES_" + set, b);
      if (mode != "INTERFACE") add("INCLUDE_DIRECTORIES", "$<BUILD_INTERFACE:" + b + ">");
      if (mode != "PRIVATE") add("INTERFACE_INCLUDE_DIRECTORIES", "$<BUILD_INTERFACE:" + b + ">");
    }
  }
  usage(I, t, plain, "SOURCES", true, false, "target_sources");
}

void b_target_link_libraries(Impl& I, Task& t, const Cmd&, Args& a) {
  need(a, 1, "target_link_libraries");
  Target* tg = I.find_target(a[0]);
  if (!tg) err("Cannot specify link libraries for target \"" + a[0] + "\" which is not built by this project.");
  auto add = [&](const char* p, const std::string& v) {
    std::string& cur = tg->props[p];
    cur += (cur.empty() ? "" : ";") + v;
  };
  std::string mode;
  for (std::size_t k = 1; k < a.size(); ++k) {
    const std::string& s = a[k];
    if (s == "PRIVATE" || s == "PUBLIC" || s == "INTERFACE" || s == "LINK_PRIVATE" || s == "LINK_PUBLIC" || s == "LINK_INTERFACE_LIBRARIES") {
      mode = s;
      continue;
    }
    if (s == "debug" || s == "optimized" || s == "general") continue;
    if (mode.empty()) {  // the plain signature
      add("LINK_LIBRARIES", s);
      if (tg->type != "EXECUTABLE") add("INTERFACE_LINK_LIBRARIES", s);
    } else if (mode == "PRIVATE" || mode == "LINK_PRIVATE") {
      if (tg->type == "INTERFACE_LIBRARY") err("INTERFACE library can only be used with the INTERFACE keyword of target_link_libraries");
      add("LINK_LIBRARIES", s);
      if (tg->type == "STATIC_LIBRARY") add("INTERFACE_LINK_LIBRARIES", "$<LINK_ONLY:" + s + ">");
    } else if (mode == "PUBLIC" || mode == "LINK_PUBLIC") {
      if (tg->type == "INTERFACE_LIBRARY") err("INTERFACE library can only be used with the INTERFACE keyword of target_link_libraries");
      add("LINK_LIBRARIES", s);
      add("INTERFACE_LINK_LIBRARIES", s);
    } else {
      add("INTERFACE_LINK_LIBRARIES", s);
    }
  }
}

void dir_append(Impl& I, Task& t, const char* prop, const std::vector<std::string>& vals, bool before = false) {
  std::string& cur = I.dir_of(t)->props[prop];
  std::string v = join(vals);
  if (v.empty()) return;
  if (cur.empty()) cur = v;
  else cur = before ? v + ";" + cur : cur + ";" + v;
}

// The directory's definitions are those at its end: the targets it has already get them too.
void dir_define(Impl& I, Task& t, const char* prop, const std::vector<std::string>& vals) {
  dir_append(I, t, prop, vals);
  const std::string add = join(vals);
  if (add.empty()) return;
  for (Target* tg : I.dir_of(t)->targets) {
    if (tg->imported || !tg->alias_of.empty() || tg->type == "INTERFACE_LIBRARY" || tg->type == "UTILITY") continue;
    std::string& cur = tg->props[prop];
    cur += (cur.empty() ? "" : ";") + add;
  }
}

void b_include_directories(Impl& I, Task& t, const Cmd&, Args& a) {
  bool before = false, system = false;
  std::vector<std::string> v;
  for (auto& s : a) {
    if (s == "BEFORE") before = true;
    else if (s == "SYSTEM") system = true;
    else if (s == "AFTER") {
    } else v.push_back(s.compare(0, 2, "$<") == 0 ? s : include_path(cur_source(I, t), s));
  }
  dir_append(I, t, "INCLUDE_DIRECTORIES", v, before);
  if (system) {
    dir_append(I, t, "SYSTEM_INCLUDE_DIRECTORIES", v);
    for (Target* tg : I.dir_of(t)->targets)
      if (!tg->imported && tg->alias_of.empty())
        tg->props["SYSTEM_INCLUDE_DIRECTORIES"] += (tg->props["SYSTEM_INCLUDE_DIRECTORIES"].empty() ? "" : ";") + join(v);
  }
  // the targets of this directory get them too
  std::string add = join(v);
  if (add.empty()) return;
  for (Target* tg : I.dir_of(t)->targets) {
    if (tg->imported || !tg->alias_of.empty() || tg->type == "INTERFACE_LIBRARY") continue;
    std::string& cur = tg->props["INCLUDE_DIRECTORIES"];
    cur = cur.empty() ? add : before ? add + ";" + cur : cur + ";" + add;
  }
}
void b_add_compile_definitions(Impl& I, Task& t, const Cmd&, Args& a) { dir_define(I, t, "COMPILE_DEFINITIONS", a); }
void b_add_compile_options(Impl& I, Task& t, const Cmd&, Args& a) { dir_append(I, t, "COMPILE_OPTIONS", a); }
void b_add_link_options(Impl& I, Task& t, const Cmd&, Args& a) { dir_append(I, t, "LINK_OPTIONS", a); }
void b_link_directories(Impl& I, Task& t, const Cmd&, Args& a) {
  std::vector<std::string> v;
  for (auto& s : a)
    if (s != "BEFORE" && s != "AFTER") v.push_back(I.abs_path(cur_source(I, t), s));
  dir_append(I, t, "LINK_DIRECTORIES", v);
}
void b_add_definitions(Impl& I, Task& t, const Cmd&, Args& a) {
  std::vector<std::string> defs, opts;
  for (auto& s : a) {
    if ((s.compare(0, 2, "-D") == 0 || s.compare(0, 2, "/D") == 0) && s.size() > 2 &&
        (std::isalpha(static_cast<unsigned char>(s[2])) || s[2] == '_'))
      defs.push_back(s.substr(2));
    else opts.push_back(s);
  }
  dir_define(I, t, "COMPILE_DEFINITIONS", defs);
  dir_define(I, t, "COMPILE_OPTIONS", opts);  // a flag of add_definitions() reaches them too
}
void b_link_libraries(Impl& I, Task& t, const Cmd&, Args& a) { dir_append(I, t, "LINK_LIBRARIES", a); }

// ---- files and paths -------------------------------------------------------------------------------------------------
std::string dirname_of(const std::string& p) {
  std::size_t s = p.find_last_of('/');
  if (s == std::string::npos) return "";
  if (s == 0) return "/";
  return p.substr(0, s);
}
std::string basename_of(const std::string& p) {
  std::size_t s = p.find_last_of('/');
  return s == std::string::npos ? p : p.substr(s + 1);
}

bool write_text(const std::string& path, const std::string& data, bool app) {
  std::ofstream f(path, app ? std::ios::binary | std::ios::app : std::ios::binary | std::ios::trunc);
  if (!f.good()) return false;
  f << data;
  return f.good();
}

bool make_dirs(const std::string& p) {
#if defined(__unix__) || defined(__APPLE__)
  std::string cur;
  std::stringstream ss(p);
  std::string part;
  if (!p.empty() && p[0] == '/') cur = "/";
  while (std::getline(ss, part, '/')) {
    if (part.empty()) continue;
    cur += (cur.empty() || cur.back() == '/' ? "" : "/") + part;
    struct stat st;
    if (stat(cur.c_str(), &st) == 0) continue;
    if (mkdir(cur.c_str(), 0777) != 0 && errno != EEXIST) return false;
  }
  return true;
#else
  return false;
#endif
}

void remove_tree(const std::string& p) {
#if defined(__unix__) || defined(__APPLE__)
  struct stat st;
  if (lstat(p.c_str(), &st) != 0) return;
  if (S_ISDIR(st.st_mode)) {
    if (DIR* d = opendir(p.c_str())) {
      while (dirent* e = readdir(d)) {
        std::string n = e->d_name;
        if (n == "." || n == "..") continue;
        remove_tree(p + "/" + n);
      }
      closedir(d);
    }
    rmdir(p.c_str());
  } else {
    unlink(p.c_str());
  }
#endif
}

bool glob_match(const char* pat, const char* s) {
  for (; *pat; ++pat, ++s) {
    if (*pat == '*') {
      for (const char* k = s;; ++k) {
        if (glob_match(pat + 1, k)) return true;
        if (!*k) return false;
      }
    }
    if (!*s) return false;
    if (*pat == '?') continue;
    if (*pat == '[') {
      const char* e = std::strchr(pat, ']');
      if (e) {
        bool neg = pat[1] == '!' || pat[1] == '^';
        bool hit = false;
        for (const char* c = pat + 1 + neg; c < e; ++c) {
          if (c + 2 < e && c[1] == '-') {
            if (*s >= c[0] && *s <= c[2]) hit = true;
            c += 2;
          } else if (*c == *s) hit = true;
        }
        if (hit == neg) return false;
        pat = e;
        continue;
      }
    }
    if (*pat != *s) return false;
  }
  return !*s;
}

void glob_walk(const std::string& dir, const std::string& rel, const std::vector<std::string>& parts, std::size_t i,
               bool recurse, std::vector<std::string>& out, bool list_dirs) {
#if defined(__unix__) || defined(__APPLE__)
  DIR* d = opendir(dir.empty() ? "." : dir.c_str());
  if (!d) return;
  std::vector<std::string> names;
  while (dirent* e = readdir(d)) {
    std::string n = e->d_name;
    if (n != "." && n != "..") names.push_back(n);
  }
  closedir(d);
  std::sort(names.begin(), names.end());
  for (const std::string& n : names) {
    std::string full = dir + (dir.empty() || dir.back() == '/' ? "" : "/") + n;
    struct stat st;
    bool is_dir = stat(full.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
    if (glob_match(parts[i].c_str(), n.c_str())) {
      if (i + 1 == parts.size()) {
        if (!is_dir || list_dirs) out.push_back(full);
      } else if (is_dir) {
        glob_walk(full, rel, parts, i + 1, recurse, out, list_dirs);
      }
    }
    if (recurse && is_dir && i + 1 == parts.size()) glob_walk(full, rel, parts, i, recurse, out, list_dirs);
  }
#endif
}

std::string relative_path(const std::string& from, const std::string& to) {
  std::vector<std::string> a, b;
  std::string p;
  std::stringstream sa(from), sb(to);
  while (std::getline(sa, p, '/'))
    if (!p.empty()) a.push_back(p);
  while (std::getline(sb, p, '/'))
    if (!p.empty()) b.push_back(p);
  std::size_t k = 0;
  while (k < a.size() && k < b.size() && a[k] == b[k]) ++k;
  // as CMake: each ".." is followed by "/", so a result that only climbs ends with one ("../../../")
  std::string out;
  for (std::size_t i = k; i < a.size(); ++i) out += "../";
  for (std::size_t i = k; i < b.size(); ++i) out += (i == k ? "" : "/") + b[i];
  return out;
}

// The path with its "." and ".." components collapsed, as get_filename_component(ABSOLUTE) does. Symbolic links are not read.
std::string collapse_path(const std::string& p) {
  std::vector<std::string> parts;
  std::stringstream ss(p);
  std::string cur;
  while (std::getline(ss, cur, '/')) {
    if (cur.empty() || cur == ".") continue;
    if (cur == "..") {
      if (!parts.empty()) parts.pop_back();
    } else {
      parts.push_back(cur);
    }
  }
  std::string out;
  for (const std::string& s : parts) out += "/" + s;
  return out.empty() ? "/" : out;
}

void b_file(Impl& I, Task& t, const Cmd&, Args& a) {
  need(a, 1, "file");
  const std::string& sub = a[0];
  std::string base = cur_source(I, t);
  if (sub == "MD5" || sub == "SHA1" || sub == "SHA224" || sub == "SHA256" || sub == "SHA384" || sub == "SHA512") {
    // file(<HASH> <file> <out>): the digest, from the host's <hash>sum tool
    need(a, 3, "file");
    const std::string path = I.abs_path(base, a[1]);
    const std::string tool = sub == "MD5" ? "md5sum" : sub == "SHA1" ? "sha1sum" : "sha" + sub.substr(3) + "sum";
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) err("file " + sub + " failed to read file \"" + path + "\"");
    ShellRun r = run_shell(tool + " < " + sh_quote(path) + " | cut -d' ' -f1");
    if (r.status != 0) err("file " + sub + " failed: " + r.out);
    while (!r.out.empty() && (r.out.back() == '\n' || r.out.back() == '\r')) r.out.pop_back();
    I.set_var(t, a[2], r.out);
  } else if (sub == "RENAME") {  // file(RENAME <old> <new> [RESULT <v>] [NO_REPLACE])
    need(a, 3, "file");
    const std::string from = I.abs_path(base, a[1]), to = I.abs_path(base, a[2]);
    std::string result_var;
    bool no_replace = false;
    for (std::size_t k = 3; k < a.size(); ++k) {
      if (a[k] == "NO_REPLACE") no_replace = true;
      else if (a[k] == "RESULT" && k + 1 < a.size()) result_var = a[++k];
      else err("file RENAME given unknown argument \"" + a[k] + "\"");
    }
    std::error_code ec;
    std::string why;
    if (no_replace && std::filesystem::exists(to, ec)) why = "NO_REPLACE";
    else {
      std::filesystem::rename(from, to, ec);
      if (ec) why = ec.message();
    }
    if (!result_var.empty()) I.set_var(t, result_var, why.empty() ? "0" : why);
    else if (!why.empty()) err("file RENAME failed to rename\n\n  " + from + "\n\nto\n\n  " + to + "\n\nbecause: " + why + "\n");
  } else if (sub == "DOWNLOAD") {
    file_download(I, t, a);
  } else if (sub == "COPY") {
    file_copy(I, t, a);
  } else if (sub == "READ") {
    need(a, 3, "file");
    std::string data;
    if (!read_text(I, I.abs_path(base, a[1]), data)) err("file failed to open for reading (" + std::string(std::strerror(errno)) + "):\n  " + I.abs_path(base, a[1]));
    long long off = 0, lim = -1;
    bool hex = false;
    for (std::size_t k = 3; k < a.size(); ++k) {
      if (a[k] == "OFFSET" && k + 1 < a.size()) off = std::atoll(a[++k].c_str());
      else if (a[k] == "LIMIT" && k + 1 < a.size()) lim = std::atoll(a[++k].c_str());
      else if (a[k] == "HEX") hex = true;
    }
    if (off > static_cast<long long>(data.size())) data.clear();
    else data = data.substr(static_cast<std::size_t>(off), lim < 0 ? std::string::npos : static_cast<std::size_t>(lim));
    if (hex) {
      static const char* d = "0123456789abcdef";
      std::string h;
      for (unsigned char c : data) {
        h += d[c >> 4];
        h += d[c & 15];
      }
      data = h;
    }
    I.set_var(t, a[2], data);
  } else if (sub == "STRINGS") {
    need(a, 3, "file");
    std::string data;
    if (!read_text(I, I.abs_path(base, a[1]), data)) err("file STRINGS file \"" + I.abs_path(base, a[1]) + "\" cannot be read.");
    std::string regex;
    for (std::size_t k = 3; k + 1 < a.size(); ++k)
      if (a[k] == "REGEX") regex = a[k + 1];
    std::vector<std::string> lines;
    std::stringstream ss(data);
    std::string line;
    Regex re;
    if (!regex.empty()) re = make_regex(regex);
    while (std::getline(ss, line)) {
      if (!line.empty() && line.back() == '\r') line.pop_back();
      if (line.empty()) continue;
      if (!regex.empty() && !re.search(line)) continue;
      std::string e;
      for (char c : line) {
        if (c == ';') e += '\\';
        e += c;
      }
      lines.push_back(e);
    }
    I.set_var(t, a[2], join(lines));
  } else if (sub == "GENERATE") {
    // file(GENERATE OUTPUT o CONTENT c | INPUT i [TARGET t] ...): written when the build files are generated,
    // with generator expressions expanded there. TARGET and CONDITION are accepted but not applied.
    std::string out, content, input;
    bool have_content = false;
    for (std::size_t k = 1; k < a.size(); ++k) {
      if (a[k] == "OUTPUT" && k + 1 < a.size()) out = a[++k];
      else if (a[k] == "CONTENT" && k + 1 < a.size()) { content = a[++k]; have_content = true; }
      else if (a[k] == "INPUT" && k + 1 < a.size()) input = a[++k];
      else if ((a[k] == "TARGET" || a[k] == "CONDITION" || a[k] == "NEWLINE_STYLE") && k + 1 < a.size()) ++k;
    }
    if (out.empty()) err("file(GENERATE) requires OUTPUT");
    if (!have_content && input.empty()) err("file(GENERATE) requires CONTENT or INPUT");
    if (!have_content) {
      std::string data;
      std::string src = I.abs_path(base, input);
      if (!read_text(I, src, data)) err("file(GENERATE) cannot read INPUT:\n  " + src);
      content = data;
    }
    I.generated_files.push_back({I.abs_path(I.dir_of(t)->binary, out), content});
  } else if (sub == "WRITE" || sub == "APPEND") {
    need(a, 2, "file");
    std::string p = I.abs_path(I.dir_of(t)->binary, a[1]);
    make_dirs(dirname_of(p));
    if (!write_text(p, join(a, 2, std::string::npos, ""), sub == "APPEND"))
      err("file failed to open for writing (" + std::string(std::strerror(errno)) + "):\n\n    " + p);
  } else if (sub == "TOUCH" || sub == "TOUCH_NOCREATE") {
    for (std::size_t k = 1; k < a.size(); ++k) {
      std::string p = I.abs_path(I.dir_of(t)->binary, a[k]);
      std::string dummy;
      if (sub == "TOUCH_NOCREATE" && !read_text(I, p, dummy)) continue;
      write_text(p, "", true);
    }
  } else if (sub == "MAKE_DIRECTORY") {
    for (std::size_t k = 1; k < a.size(); ++k)
      if (!make_dirs(I.abs_path(base, a[k]))) err("file failed to create directory:\n\n    " + I.abs_path(base, a[k]));
  } else if (sub == "REMOVE" || sub == "REMOVE_RECURSE") {
    for (std::size_t k = 1; k < a.size(); ++k) {
      if (a[k].empty()) continue;
      std::string p = I.abs_path(base, a[k]);
#if defined(__unix__) || defined(__APPLE__)
      if (sub == "REMOVE_RECURSE") remove_tree(p);
      else unlink(p.c_str());
#endif
    }
  } else if (sub == "GLOB" || sub == "GLOB_RECURSE") {
    need(a, 2, "file");
    std::string relto;
    bool list_dirs = sub == "GLOB";
    std::vector<std::string> out;
    for (std::size_t k = 2; k < a.size(); ++k) {
      if (a[k] == "RELATIVE" && k + 1 < a.size()) {
        relto = a[++k];
        continue;
      }
      if (a[k] == "LIST_DIRECTORIES" && k + 1 < a.size()) {
        list_dirs = !is_off(a[++k]);
        continue;
      }
      if (a[k] == "CONFIGURE_DEPENDS" || a[k] == "FOLLOW_SYMLINKS") continue;
      std::string pat = I.abs_path(base, a[k]);
      std::vector<std::string> parts;
      std::string fixed = "/";
      {
        std::stringstream ss(pat);
        std::string p;
        bool wild = false;
        while (std::getline(ss, p, '/')) {
          if (p.empty()) continue;
          if (!wild && p.find_first_of("*?[") == std::string::npos) fixed += (fixed.back() == '/' ? "" : "/") + p;
          else {
            wild = true;
            parts.push_back(p);
          }
        }
      }
      if (parts.empty()) {
        std::string dummy;
        struct stat st;
        if (stat(fixed.c_str(), &st) == 0) out.push_back(fixed);
        continue;
      }
      glob_walk(fixed, "", parts, 0, sub == "GLOB_RECURSE", out, list_dirs);
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    if (!relto.empty())
      for (auto& o : out) o = relative_path(I.abs_path(base, relto), o);
    I.set_var(t, a[1], join(out));
  } else if (sub == "RELATIVE_PATH") {
    need(a, 4, "file");
    I.set_var(t, a[1], relative_path(a[2], a[3]));
  } else if (sub == "TO_CMAKE_PATH" || sub == "TO_NATIVE_PATH") {
    need(a, 3, "file");
    std::string v = a[1];
    if (sub == "TO_CMAKE_PATH") {
      std::replace(v.begin(), v.end(), '\\', '/');
#if !defined(_WIN32)
      std::replace(v.begin(), v.end(), ':', ';');
#endif
    }
    I.set_var(t, a[2], v);
  } else if (sub == "REAL_PATH") {
    need(a, 3, "file");
    std::string p = I.abs_path(base, a[1]);
#if defined(__unix__) || defined(__APPLE__)
    char buf[4096];
    if (realpath(p.c_str(), buf)) p = buf;
#endif
    I.set_var(t, a[2], p);
  } else if (sub == "CONFIGURE") {
    std::string outp, content;
    bool at_only = false, esc = false;
    for (std::size_t k = 1; k < a.size(); ++k) {
      if (a[k] == "OUTPUT" && k + 1 < a.size()) outp = a[++k];
      else if (a[k] == "CONTENT" && k + 1 < a.size()) content = a[++k];
      else if (a[k] == "@ONLY") at_only = true;
      else if (a[k] == "ESCAPE_QUOTES") esc = true;
    }
    std::string p = I.abs_path(I.dir_of(t)->binary, outp);
    make_dirs(dirname_of(p));
    write_text(p, configure(I, t, content, at_only, esc), false);
  } else if (sub == "CHMOD" || sub == "CHMOD_RECURSE") {
    // file(CHMOD <files>... [DIRECTORY <dirs>...] [PERMISSIONS <perm>...] [FILE_PERMISSIONS ...] [DIRECTORY_PERMISSIONS ...])
    // Permissions as CMake's names; the files and directories are as given (relative to the current binary directory).
#if defined(__unix__) || defined(__APPLE__)
    auto bits = [&](const std::vector<std::string>& names, unsigned& out) {
      static const std::pair<const char*, unsigned> table[] = {
          {"OWNER_READ", 0400}, {"OWNER_WRITE", 0200}, {"OWNER_EXECUTE", 0100}, {"GROUP_READ", 040},
          {"GROUP_WRITE", 020}, {"GROUP_EXECUTE", 010}, {"WORLD_READ", 04},    {"WORLD_WRITE", 02},
          {"WORLD_EXECUTE", 01}};
      for (const std::string& n : names) {
        bool found = false;
        for (const auto& e : table)
          if (n == e.first) { out |= e.second; found = true; break; }
        if (!found && n != "SETUID" && n != "SETGID") err("file CHMOD does not recognize permission " + n);
      }
    };
    enum Part { Files, Dirs, Perm, FilePerm, DirPerm } part = Files;
    std::vector<std::string> files, dirs, perm, fperm, dperm;
    for (std::size_t k = 1; k < a.size(); ++k) {
      const std::string& x = a[k];
      if (x == "DIRECTORY") part = Dirs;
      else if (x == "PERMISSIONS") part = Perm;
      else if (x == "FILE_PERMISSIONS") part = FilePerm;
      else if (x == "DIRECTORY_PERMISSIONS") part = DirPerm;
      else if (part == Files) files.push_back(x);
      else if (part == Dirs) dirs.push_back(x);
      else if (part == Perm) perm.push_back(x);
      else if (part == FilePerm) fperm.push_back(x);
      else dperm.push_back(x);
    }
    // PERMISSIONS is the default for files and directories; FILE_PERMISSIONS and DIRECTORY_PERMISSIONS replace it.
    unsigned pm = 0, fmode = 0, dmode = 0;
    bits(perm, pm);
    fmode = pm;
    dmode = pm;
    if (!fperm.empty()) { fmode = 0; bits(fperm, fmode); }
    if (!dperm.empty()) { dmode = 0; bits(dperm, dmode); }
    bool recurse = sub == "CHMOD_RECURSE";
    bool set_files = !perm.empty() || !fperm.empty(), set_dirs = !perm.empty() || !dperm.empty();
    auto apply_file = [&](const std::string& p, unsigned mode) {
      struct stat st;
      if (stat(p.c_str(), &st) != 0) err("file CHMOD failed to stat:\n  " + p);
      if (S_ISDIR(st.st_mode)) return;
      if (chmod(p.c_str(), mode) != 0) err("file CHMOD failed for:\n  " + p);
    };
    std::function<void(const std::string&)> walk = [&](const std::string& dir) {
      DIR* d = opendir(dir.c_str());
      if (!d) return;
      while (struct dirent* e = readdir(d)) {
        std::string n = e->d_name;
        if (n == "." || n == "..") continue;
        std::string c = dir + "/" + n;
        struct stat st;
        if (lstat(c.c_str(), &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
          if (set_dirs && dmode) chmod(c.c_str(), dmode);
          walk(c);
        } else if (set_files && fmode) {
          chmod(c.c_str(), fmode);
        }
      }
      closedir(d);
    };
    for (const std::string& f : files) {
      std::string p = I.abs_path(base, f);
      if (recurse) {
        struct stat st;
        if (stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
          if (set_dirs && dmode) chmod(p.c_str(), dmode);
          walk(p);
        }
        else if (set_files && fmode) apply_file(p, fmode);
      } else if (set_files && fmode) {
        apply_file(p, fmode);
      }
    }
    for (const std::string& dname : dirs) {
      std::string p = I.abs_path(base, dname);
      if (set_dirs && dmode && chmod(p.c_str(), dmode) != 0) err("file CHMOD failed for directory:\n  " + p);
      if (recurse) walk(p);
    }
#endif
  } else if (sub == "SIZE") {
    need(a, 3, "file");
    std::string data;
    if (!read_text(I, I.abs_path(base, a[1]), data)) err("SIZE requested of path that is not readable:\n  " + a[1]);
    I.set_var(t, a[2], std::to_string(data.size()));
  } else {
    err("file does not recognize sub-command " + sub);
  }
}

void b_configure_file(Impl& I, Task& t, const Cmd&, Args& a) {
  need(a, 2, "configure_file");
  bool at_only = false, esc = false, copy = false;
  for (std::size_t k = 2; k < a.size(); ++k) {
    if (a[k] == "@ONLY") at_only = true;
    else if (a[k] == "ESCAPE_QUOTES") esc = true;
    else if (a[k] == "COPYONLY") copy = true;
  }
  std::string in = I.abs_path(cur_source(I, t), a[0]), data;
  if (!read_text(I, in, data)) err("configure_file Problem configuring file\n\n  " + in);
  std::string out = I.abs_path(I.dir_of(t)->binary, a[1]);
  if (!a[1].empty() && a[1].back() == '/') out += basename_of(in);
  make_dirs(dirname_of(out));
  std::string res = copy ? data : configure(I, t, data, at_only, esc);
  std::string old;
  if (read_text(I, out, old) && old == res) return;
  if (!write_text(out, res, false)) err("configure_file Problem configuring file\n\n  " + out);
}

void b_get_filename_component(Impl& I, Task& t, const Cmd&, Args& a) {
  need(a, 3, "get_filename_component");
  const std::string& f = a[1];
  const std::string& mode = a[2];
  std::string base = cur_source(I, t), r;
  for (std::size_t k = 3; k + 1 < a.size(); ++k)
    if (a[k] == "BASE_DIR") base = a[k + 1];
  std::string name = basename_of(f);
  if (mode == "DIRECTORY" || mode == "PATH") r = dirname_of(f);
  else if (mode == "NAME") r = name;
  else if (mode == "EXT") {
    std::size_t d = name.find('.');
    r = d == std::string::npos ? "" : name.substr(d);
  } else if (mode == "NAME_WE") {
    std::size_t d = name.find('.');
    r = name.substr(0, d);
  } else if (mode == "LAST_EXT") {
    std::size_t d = name.rfind('.');
    r = d == std::string::npos ? "" : name.substr(d);
  } else if (mode == "NAME_WLE") {
    std::size_t d = name.rfind('.');
    r = name.substr(0, d);
  } else if (mode == "ABSOLUTE" || mode == "REALPATH") {
    r = I.abs_path(base, f);
    if (!r.empty() && r[0] == '/') r = collapse_path(r);
#if defined(__unix__) || defined(__APPLE__)
    char buf[4096];
    if (mode == "REALPATH" && realpath(r.c_str(), buf)) r = buf;
#endif
  } else if (mode == "PROGRAM") {
    r = f;
  } else {
    err("get_filename_component unknown component " + mode);
  }
  if (a.back() == "CACHE") {
    if (!I.cache.count(a[0])) I.cache[a[0]] = CacheEntry{r, "STRING", "", {}};
  } else {
    I.set_var(t, a[0], r);
  }
}

void b_find_program(Impl& I, Task& t, const Cmd&, Args& a) {
  need(a, 2, "find_program");
  const std::string& var = a[0];
  std::optional<std::string> cur = I.get(*I.top, var);
  auto ce = I.cache.find(var);
  if (ce != I.cache.end() && !is_off(ce->second.value)) return;
  std::vector<std::string> names, paths;
  bool required = false;
  int mode = 0;
  for (std::size_t k = 1; k < a.size(); ++k) {
    const std::string& s = a[k];
    if (s == "NAMES") mode = 1;
    else if (s == "PATHS" || s == "HINTS") mode = 2;
    else if (s == "REQUIRED") required = true;
    else if (s == "DOC" || s == "PATH_SUFFIXES") mode = 3;
    else if (s.compare(0, 3, "NO_") == 0 || s == "NAMES_PER_DIR") {
    } else if (mode == 2) paths.push_back(s);
    else if (mode == 3) {
    } else names.push_back(s);
  }
  if (const char* p = std::getenv("PATH")) {
    std::stringstream ss(p);
    std::string d;
    while (std::getline(ss, d, ':'))
      if (!d.empty()) paths.push_back(d);
  }
  std::string found;
  for (const std::string& n : names) {
    if (n.find('/') != std::string::npos) {
#if defined(__unix__) || defined(__APPLE__)
      if (access(n.c_str(), X_OK) == 0) found = n;
#endif
    }
    for (const std::string& d : paths) {
      if (!found.empty()) break;
      std::string c = d + "/" + n;
#if defined(__unix__) || defined(__APPLE__)
      struct stat st;
      if (stat(c.c_str(), &st) == 0 && S_ISREG(st.st_mode) && access(c.c_str(), X_OK) == 0) found = c;
#endif
    }
    if (!found.empty()) break;
  }
  (void)cur;
  CacheEntry& e = I.cache[var];
  e.value = found.empty() ? var + "-NOTFOUND" : found;
  e.type = "FILEPATH";
  if (found.empty() && required) err("Could not find " + var + " using the following names: " + join(names, 0, std::string::npos, ", "));
}

// find_library() and find_path(): the search directories (HINTS and PATHS, CMAKE_LIBRARY_PATH or CMAKE_INCLUDE_PATH, then the
// system prefixes with their lib/<arch>, lib, lib64 or include directories), the names (lib<name>.so, lib<name>.a for a
// library; the header itself for a path), and the result in the cache as CMake stores it. A cached result that is not
// NOTFOUND is kept and nothing is searched.
namespace {

struct FindOpts {
  std::vector<std::string> names, hints, paths, suffixes;
  bool required = false, no_default = false;
};

FindOpts parse_find(const Args& a, std::size_t from) {
  FindOpts o;
  int mode = 0;  // 0: names, 1: HINTS, 2: PATHS, 3: PATH_SUFFIXES, 4: skipped (DOC, NAMES_PER_DIR ...)
  for (std::size_t k = from; k < a.size(); ++k) {
    const std::string& s = a[k];
    if (s == "NAMES") mode = 0;
    else if (s == "HINTS") mode = 1;
    else if (s == "PATHS") mode = 2;
    else if (s == "PATH_SUFFIXES") mode = 3;
    else if (s == "DOC") mode = 4;
    else if (s == "REQUIRED") { o.required = true; mode = 5; }
    else if (s == "NO_DEFAULT_PATH") { o.no_default = true; mode = 5; }
    else if (s == "NAMES_PER_DIR" || s.compare(0, 3, "NO_") == 0 || s == "CMAKE_FIND_ROOT_PATH_BOTH" ||
             s == "ONLY_CMAKE_FIND_ROOT_PATH") mode = 5;
    else if (mode == 0) o.names.push_back(s);
    else if (mode == 1) o.hints.push_back(s);
    else if (mode == 2) o.paths.push_back(s);
    else if (mode == 3) o.suffixes.push_back(s);
  }
  return o;
}

// The directories to search, in CMake's order.
std::vector<std::string> search_dirs(Impl& I, Task& t, const FindOpts& o, bool library) {
  std::vector<std::string> dirs;
  auto add = [&](const std::string& d) {
    if (std::find(dirs.begin(), dirs.end(), d) == dirs.end()) dirs.push_back(d);
  };
  std::string arch = I.get(*I.top, "CMAKE_LIBRARY_ARCHITECTURE").value_or("");
  // HINTS and PATHS: a prefix is searched as a directory, and its lib (or include) subdirectory
  for (const std::vector<std::string>* list : {&o.hints, &o.paths}) {
    for (const std::string& p : *list) {
      std::string base = I.abs_path(cur_source(I, t), p);
      if (library) {
        if (!arch.empty()) add(base + "/lib/" + arch);
        add(base + "/lib");
      } else {
        add(base + "/include");
      }
      add(base);
    }
  }
  if (!o.no_default) {
    for (const std::string& d : list_of(I, t, library ? "CMAKE_LIBRARY_PATH" : "CMAKE_INCLUDE_PATH")) add(d);
  }
  if (!o.no_default) {
    std::vector<std::string> prefixes = list_of(I, t, "CMAKE_SYSTEM_PREFIX_PATH");
    if (prefixes.empty()) prefixes = {"/usr/local", "/usr", "/"};
    for (const std::string& pre : prefixes) {
      if (library) {
        if (!arch.empty()) add(pre + "/lib/" + arch);
        add(pre + "/lib");
        add(pre + "/lib64");
      } else {
        add(pre + "/include");
        if (!arch.empty()) add(pre + "/include/" + arch);
      }
    }
  }
  // PATH_SUFFIXES: each directory again with the suffix appended
  std::vector<std::string> out;
  for (const std::string& d : dirs) {
    out.push_back(d);
    for (const std::string& sfx : o.suffixes) out.push_back(d + "/" + sfx);
  }
  return out;
}

bool is_regular_file(const std::string& p) {
#if defined(__unix__) || defined(__APPLE__)
  struct stat st;
  return stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode);
#else
  (void)p;
  return false;
#endif
}

bool is_directory(const std::string& p) {
#if defined(__unix__) || defined(__APPLE__)
  struct stat st;
  return stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
#else
  (void)p;
  return false;
#endif
}

// find_library(<VAR> names... [HINTS|PATHS ...] [REQUIRED]) or find_path(<VAR> names...) into the cache
void find_into_cache(Impl& I, Task& t, Args& a, const char* what, bool library) {
  need(a, 2, what);
  const std::string& var = a[0];
  auto ce = I.cache.find(var);
  if (ce != I.cache.end() && ce->second.value.size() >= 9 &&
      ce->second.value.compare(ce->second.value.size() - 9, 9, "-NOTFOUND") != 0)
    return;
  FindOpts o = parse_find(a, 1);
  std::string found;
  for (const std::string& d : search_dirs(I, t, o, library)) {
    for (const std::string& n : o.names) {
      if (library) {
        for (const char* sfx : {".so", ".a"}) {
          std::string p = d + "/lib" + n + sfx;
          if (is_regular_file(p)) { found = p; break; }
        }
        if (found.empty() && n.find('.') != std::string::npos && is_regular_file(d + "/" + n)) found = d + "/" + n;
      } else if (is_regular_file(d + "/" + n) || is_directory(d + "/" + n)) {
        found = std::string(what) == "find_file" ? d + "/" + n : d;  // find_path gives the directory that holds the header
      }
      if (!found.empty()) break;
    }
    if (!found.empty()) break;
  }
  CacheEntry& e = I.cache[var];
  e.value = found.empty() ? var + "-NOTFOUND" : found;
  e.type = library ? "FILEPATH" : "PATH";
  if (found.empty() && o.required) {
    err("Could not find " + var + " using the following names: " + join(o.names, 0, std::string::npos, ", "));
  }
}

}  // namespace

void b_find_library(Impl& I, Task& t, const Cmd&, Args& a) { find_into_cache(I, t, a, "find_library", true); }
void b_find_path(Impl& I, Task& t, const Cmd&, Args& a) { find_into_cache(I, t, a, "find_path", false); }
void b_find_file(Impl& I, Task& t, const Cmd&, Args& a) { find_into_cache(I, t, a, "find_file", false); }

// find_package() in module mode: the Find<Name>.cmake on CMAKE_MODULE_PATH is included in the caller's scope, and a
// check command appended to it reads <Name>_FOUND once it has run (REQUIRED fails there). CONFIG mode (<Name>Config.cmake
// files) is not supported: the package is not found.
namespace {

bool is_true_value(const std::string& v) {
  if (v.empty()) return false;
  std::string u = upper(v);
  if (u == "0" || u == "OFF" || u == "NO" || u == "FALSE" || u == "N" || u == "IGNORE" || u == "NOTFOUND") return false;
  if (u.size() >= 9 && u.compare(u.size() - 9, 9, "-NOTFOUND") == 0) return false;
  return true;
}

}  // namespace

// ---- find_package, config mode ----------------------------------------------------------------------------------------
// The package configuration files (<Name>Config.cmake, <name>-config.cmake) under the prefixes CMake searches. The files
// that qualify are listed here; a script then checks their version files and loads the first compatible one.
struct PackageSearch {
  std::string name;
  std::vector<std::string> names, configs, hints, paths, suffixes;
  bool config_only = false;  // an argument only config mode has
  bool no_default = false, no_root = false, no_cmake = false, no_env = false, no_system_env = false, no_system = false, no_registry = false;
};

std::string lower_of(std::string s) {
  for (char& ch : s) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  return s;
}

// The entries of DIR whose name starts with one of PREFIXES (case ignored), sorted; EXACT: the whole name.
std::vector<std::string> entries(const std::string& dir, const std::vector<std::string>& prefixes, bool exact) {
  std::vector<std::string> out;
  std::error_code ec;
  for (std::filesystem::directory_iterator it(dir.empty() ? "/" : dir, ec), end; !ec && it != end; it.increment(ec)) {
    const std::string n = lower_of(it->path().filename().string());
    for (const std::string& p : prefixes) {
      const std::string want = lower_of(p);
      // the name before the type: only a matching entry is stat'ed (a library directory holds thousands of files)
      if (exact ? n == want : n.compare(0, want.size(), want) == 0) {
        if (!it->is_directory(ec)) break;
        out.push_back(dir + "/" + it->path().filename().string());
        break;
      }
    }
  }
  std::sort(out.begin(), out.end());
  return out;
}

// The directories below a prefix that may hold a configuration file (find_package's "Config Mode Search Procedure").
std::vector<std::string> package_dirs(const std::string& prefix, const PackageSearch& s, const std::string& arch) {
  std::vector<std::string> out{prefix};
  auto add = [&](const std::vector<std::string>& v) { out.insert(out.end(), v.begin(), v.end()); };
  add(entries(prefix, {"cmake"}, true));
  for (const std::string& d : entries(prefix, s.names, false)) {
    out.push_back(d);
    for (const std::string& c : entries(d, {"cmake"}, true)) {
      out.push_back(c);
      add(entries(c, s.names, false));
    }
  }
  std::vector<std::string> libs;
  if (!arch.empty()) libs.push_back(prefix + "/lib/" + arch);
  for (const char* l : {"lib64", "lib32", "libx32", "lib", "share"}) libs.push_back(prefix + "/" + l);
  for (const std::string& l : libs) {
    for (const std::string& c : entries(l, {"cmake"}, true)) add(entries(c, s.names, false));
    for (const std::string& d : entries(l, s.names, false)) {
      out.push_back(d);
      for (const std::string& c : entries(d, {"cmake"}, true)) out.push_back(c);
    }
  }
  return out;
}

struct Candidate {
  std::string config, version_file;
};

std::vector<Candidate> package_candidates(Impl& I, Task& t, const PackageSearch& s) {
  std::vector<std::string> names = s.configs;
  if (names.empty())
    for (const std::string& n : s.names) names.push_back(n + "Config.cmake"), names.push_back(lower_of(n) + "-config.cmake");
  std::vector<Candidate> out;
  std::set<std::string> seen;
  std::error_code ec;
  auto look = [&](const std::string& dir) {
    for (const std::string& f : names) {
      const std::string path = dir + "/" + f;
      if (!std::filesystem::is_regular_file(path, ec) || !seen.insert(path).second) continue;
      Candidate c{path, ""};
      const std::string stem = path.size() > 6 && path.compare(path.size() - 6, 6, ".cmake") == 0 ? path.substr(0, path.size() - 6) : path;
      for (const char* suffix : {"Version.cmake", "-version.cmake"})
        if (std::filesystem::is_regular_file(stem + suffix, ec)) {
          c.version_file = stem + suffix;
          break;
        }
      out.push_back(c);
    }
  };
  auto absolute_of = [&](const std::string& p) {
    std::string a = I.abs_path(cur_source(I, t), p);
    while (a.size() > 1 && a.back() == '/') a.pop_back();
    return a == "/" ? std::string() : a;
  };
  auto env_list = [](const std::string& name, char sep) {
    std::vector<std::string> v;
    const char* e = std::getenv(name.c_str());
    const std::string all = e ? e : "";
    for (std::size_t from = 0; from < all.size();) {
      std::size_t to = all.find(sep, from);
      if (to == std::string::npos) to = all.size();
      if (to > from) v.push_back(all.substr(from, to - from));
      from = to + 1;
    }
    return v;
  };
  const std::string arch = I.var(t, "CMAKE_LIBRARY_ARCHITECTURE").value_or("");
  std::set<std::string> searched;
  auto search = [&](const std::vector<std::string>& prefixes) {
    for (const std::string& p : prefixes) {
      if (p.empty()) continue;
      const std::string prefix = absolute_of(p);
      if (!searched.insert(prefix).second) continue;
      for (const std::string& dir : package_dirs(prefix, s, arch)) {
        look(dir.empty() ? "/" : dir);
        for (const std::string& suffix : s.suffixes) look(dir + "/" + suffix);
      }
    }
  };
  // FetchContent's redirected packages, then <Name>_DIR
  if (const std::string r = I.var(t, "CMAKE_FIND_PACKAGE_REDIRECTS_DIR").value_or(""); !r.empty()) look(r);
  if (const std::string d = I.var(t, s.name + "_DIR").value_or(""); !d.empty() && d.find("-NOTFOUND") == std::string::npos)
    look(absolute_of(d));
  if (!s.no_default && !s.no_root) {
    for (const std::string& v : {s.name + "_ROOT", upper(s.name) + "_ROOT"}) search(list_of(I, t, v));
    for (const std::string& v : {s.name + "_ROOT", upper(s.name) + "_ROOT"}) search(env_list(v, ':'));
  }
  if (!s.no_default && !s.no_cmake) search(list_of(I, t, "CMAKE_PREFIX_PATH"));
  if (!s.no_default && !s.no_env) {
    for (const std::string& d : env_list(s.name + "_DIR", ':')) look(absolute_of(d));
    search(env_list("CMAKE_PREFIX_PATH", ':'));
  }
  search(s.hints);
  if (!s.no_default && !s.no_system_env)
    for (std::string d : env_list("PATH", ':')) {
      for (const char* tail : {"/bin", "/sbin"}) {
        const std::size_t n = std::strlen(tail);
        if (d.size() >= n && d.compare(d.size() - n, n, tail) == 0) {
          d.erase(d.size() - n);
          break;
        }
      }
      search({d.empty() ? "/" : d});
    }
  // the user package registry: each file of ~/.cmake/packages/<Name> names a directory (export(PACKAGE) writes them)
  const std::string use = I.var(t, "CMAKE_FIND_USE_PACKAGE_REGISTRY").value_or("");
  const char* home = std::getenv("HOME");
  if (!s.no_default && !s.no_registry && home && (use.empty() || is_true_value(use)) &&
      !is_true_value(I.var(t, "CMAKE_FIND_PACKAGE_NO_PACKAGE_REGISTRY").value_or(""))) {
    std::vector<std::string> files, dirs;
    std::error_code walk;
    for (std::filesystem::directory_iterator it(std::string(home) + "/.cmake/packages/" + s.name, walk), end; !walk && it != end;
         it.increment(walk))
      files.push_back(it->path().string());
    std::sort(files.begin(), files.end());
    for (const std::string& f : files) {
      std::ifstream in(f);
      std::string line;
      if (std::getline(in, line) && !line.empty() && line[0] == '/') dirs.push_back(line);
    }
    search(dirs);
  }
  if (!s.no_default && !s.no_system) {
    std::vector<std::string> system = list_of(I, t, "CMAKE_SYSTEM_PREFIX_PATH");
    if (system.empty()) system = {"/usr/local", "/usr", "/", "/opt"};
    search(system);
  }
  search(s.paths);
  return out;
}

// [==[text]==], with as many "=" as the text needs
std::string bracketed(const std::string& text) {
  std::string eq = "==";
  while (text.find("]" + eq + "]") != std::string::npos) eq += "=";
  return "[" + eq + "[" + text + "]" + eq + "]";
}

// The script that checks each candidate's version file, loads the first compatible one and reports the result.
std::string config_script(const std::string& name, const std::vector<Candidate>& found, const std::string& version,
                          bool exact, bool required, bool quiet) {
  std::vector<std::string> parts;  // of the requested version
  for (std::size_t from = 0; !version.empty() && from <= version.size();) {
    std::size_t to = version.find('.', from);
    if (to == std::string::npos) to = version.size();
    parts.push_back(version.substr(from, to - from));
    from = to + 1;
  }
  std::string s = "set(_nfcast_cfg \"\")\nset(_nfcast_ver \"\")\nset(_nfcast_considered \"\")\n";
  for (const Candidate& c : found) {
    s += "if(NOT _nfcast_cfg)\n";
    if (c.version_file.empty()) {
      if (version.empty()) s += "  set(_nfcast_cfg " + bracketed(c.config) + ")\n";
      else s += "  list(APPEND _nfcast_considered " + bracketed(c.config + ", version: unknown") + ")\n";
    } else {
      s += "  block(SCOPE_FOR VARIABLES PROPAGATE _nfcast_cfg _nfcast_ver _nfcast_considered)\n";
      s += "    set(PACKAGE_FIND_NAME " + bracketed(name) + ")\n";
      s += "    set(PACKAGE_FIND_VERSION " + bracketed(version.substr(0, version.find("..."))) + ")\n";
      if (const std::size_t dots = version.find("..."); dots != std::string::npos)
        s += "    set(PACKAGE_FIND_VERSION_RANGE " + bracketed(version) + ")\n    set(PACKAGE_FIND_VERSION_MIN " +
             bracketed(version.substr(0, dots)) + ")\n    set(PACKAGE_FIND_VERSION_MAX " + bracketed(version.substr(dots + 3)) + ")\n";
      static const char* const keys[] = {"MAJOR", "MINOR", "PATCH", "TWEAK"};
      for (std::size_t k = 0; k < 4; ++k)
        s += std::string("    set(PACKAGE_FIND_VERSION_") + keys[k] + " " + bracketed(k < parts.size() ? parts[k] : "0") + ")\n";
      s += "    set(PACKAGE_FIND_VERSION_COUNT " + std::to_string(std::min<std::size_t>(parts.size(), 4)) + ")\n";
      s += "    include(" + bracketed(c.version_file) + ")\n";
      const std::string ok = version.empty() ? "" : exact ? " AND PACKAGE_VERSION_EXACT" : " AND (PACKAGE_VERSION_COMPATIBLE OR PACKAGE_VERSION_EXACT)";
      s += "    if(NOT PACKAGE_VERSION_UNSUITABLE" + ok + ")\n";
      s += "      set(_nfcast_cfg " + bracketed(c.config) + ")\n      set(_nfcast_ver \"${PACKAGE_VERSION}\")\n";
      s += "    else()\n      set(_nfcast_entry " + bracketed(c.config) + ")\n";
      s += "      list(APPEND _nfcast_considered \"${_nfcast_entry}, version: ${PACKAGE_VERSION}\")\n";
      s += "    endif()\n  endblock()\n";
    }
    s += "endif()\n";
  }
  const std::string dir_var = name + "_DIR";
  s += "if(_nfcast_cfg)\n"
       "  get_filename_component(_nfcast_dir \"${_nfcast_cfg}\" PATH)\n"
       "  set(" + dir_var + " \"${_nfcast_dir}\" CACHE PATH \"The directory containing a CMake configuration file for " + name + ".\" FORCE)\n"
       "  set(" + name + "_CONFIG \"${_nfcast_cfg}\")\n"
       "  set(" + name + "_CONSIDERED_CONFIGS \"${_nfcast_cfg}\")\n"
       "  if(_nfcast_ver)\n"
       "    set(" + name + "_VERSION \"${_nfcast_ver}\")\n"
       "    string(REPLACE \".\" \";\" _nfcast_parts \"${_nfcast_ver}\")\n"
       "    list(LENGTH _nfcast_parts " + name + "_VERSION_COUNT)\n"
       "    set(_nfcast_i 0)\n"
       "    foreach(_nfcast_key MAJOR MINOR PATCH TWEAK)\n"
       "      set(" + name + "_VERSION_${_nfcast_key} 0)\n"
       "      if(_nfcast_i LESS " + name + "_VERSION_COUNT)\n"
       "        list(GET _nfcast_parts ${_nfcast_i} " + name + "_VERSION_${_nfcast_key})\n"
       "      endif()\n"
       "      math(EXPR _nfcast_i \"${_nfcast_i} + 1\")\n"
       "    endforeach()\n"
       "  endif()\n"
       "  unset(" + name + "_FOUND)\n"
       "  set(_nfcast_outer \"${CMAKE_FIND_PACKAGE_NAME}\")\n"
       "  set(CMAKE_FIND_PACKAGE_NAME " + bracketed(name) + ")\n"
       "  include(\"${_nfcast_cfg}\")\n"
       "  set(CMAKE_FIND_PACKAGE_NAME \"${_nfcast_outer}\")\n"
       "  if(NOT DEFINED " + name + "_FOUND)\n    set(" + name + "_FOUND 1)\n  endif()\n"
       "else()\n"
       "  set(" + name + "_FOUND 0)\n"
       "  set(" + dir_var + " \"" + dir_var + "-NOTFOUND\" CACHE PATH \"The directory containing a CMake configuration file for " + name + ".\" FORCE)\n"
       "endif()\n";
  s += "_nfcast_find_package_config_check(" + bracketed(name) + " " + (required ? "1" : "0") + " " + (quiet ? "1" : "0") + " " +
       bracketed(version) + " ${_nfcast_considered})\n";
  return s;
}

std::string no_config_text(const std::string& name, bool module_too, const std::string& version) {
  const std::string lower = lower_of(name);
  std::string text = module_too ? "By not providing \"Find" + name + ".cmake\" in CMAKE_MODULE_PATH this project has asked CMake to find a "
                                  "package configuration file provided by \"" + name + "\", but CMake did not find one.\n\n"
                                : std::string();
  text += "Could not find a package configuration file provided by \"" + name + "\"" +
          (version.empty() ? std::string() : " (requested version " + version + ")") + " with any of the following names:\n\n"
          "  " + name + "Config.cmake\n  " + lower + "-config.cmake\n\n"
          "Add the installation prefix of \"" + name + "\" to CMAKE_PREFIX_PATH or set \"" + name + "_DIR\" to a directory "
          "containing one of the above files.  If \"" + name + "\" provides a separate development package or SDK, be sure it "
          "has been installed.";
  return text;
}

// After the script of config mode: <Name>_FOUND, else the message CMake gives (an error when REQUIRED).
void b_find_package_config_check(Impl& I, Task& t, const Cmd& c, Args& a) {
  need(a, 4, "find_package");
  const std::string name = a[0], version = a[3];
  const bool required = a[1] == "1", quiet = a[2] == "1";
  std::vector<std::string> considered;
  for (std::size_t k = 4; k < a.size(); ++k)
    if (!a[k].empty()) considered.push_back(a[k]);
  for (const char* v : {"_nfcast_cfg", "_nfcast_ver", "_nfcast_considered", "_nfcast_dir", "_nfcast_parts", "_nfcast_i", "_nfcast_entry", "_nfcast_outer"})
    I.unset_var(t, v);
  if (I.var(t, "CMAKE_FIND_PACKAGE_NAME").value_or("x").empty()) I.unset_var(t, "CMAKE_FIND_PACKAGE_NAME");
  if (is_true_value(I.var(t, name + "_FOUND").value_or(""))) return;
  I.set_var(t, name + "_FOUND", "0");
  std::string text;
  const std::string config = I.var(t, name + "_CONFIG").value_or("");
  const std::string said = I.var(t, name + "_NOT_FOUND_MESSAGE").value_or("");
  const bool loaded = I.var(t, name + "_DIR").value_or("").find("-NOTFOUND") == std::string::npos;
  if (loaded)
    text = "Found package configuration file:\n\n  " + config + "\n\nbut it set " + name + "_FOUND to FALSE so package \"" + name +
           "\" is considered to be NOT FOUND." + (said.empty() ? std::string() : "  Reason given by package:\n\n" + said + "\n");
  else if (!considered.empty()) {
    text = "Could not find a configuration file for package \"" + name + "\" that is compatible with requested version \"" + version +
           "\".\n\nThe following configuration files were considered but not accepted:\n\n";
    for (const std::string& x : considered) text += "  " + x + "\n";
  } else {
    const bool config_asked = I.var(t, name + "_FIND_NO_MODULE").value_or("") == "1";
    if (config_asked && !required) {  // CONFIG (or an argument only config mode has): CMake says it in one status line
      if (!quiet) I.emit(MessageLevel::Status, &t, "find_package", "Could NOT find " + name + " (missing: " + name + "_DIR)");
      return;
    }
    text = no_config_text(name, !config_asked, version);
  }
  if (required) err(text);
  if (!quiet) I.emit(MessageLevel::Warning, &t, c.orig, text);
}

void b_find_package(Impl& I, Task& t, const Cmd& c, Args& a) {
  need(a, 1, "find_package");
  const std::string name = a[0];
  bool required = false, quiet = false, exact = false, config = false;
  std::string version;
  std::vector<std::string> comps, opt_comps;
  PackageSearch search;
  search.name = name;
  std::vector<std::string>* into = nullptr;  // the list of the keyword before
  int list = 0;  // 1: COMPONENTS, 2: OPTIONAL_COMPONENTS
  for (std::size_t k = 1; k < a.size(); ++k) {
    const std::string& s = a[k];
    if (k == 1 && !s.empty() && std::isdigit(static_cast<unsigned char>(s[0]))) version = s;
    else if (s == "REQUIRED") required = true;
    else if (s == "QUIET") quiet = true;
    else if (s == "EXACT") exact = true;
    else if (s == "CONFIG" || s == "NO_MODULE") config = true;
    else if (s == "MODULE") config = false;
    else if (s == "COMPONENTS") list = 1, into = nullptr;
    else if (s == "OPTIONAL_COMPONENTS") list = 2, into = nullptr;
    else if (s == "NAMES" || s == "CONFIGS" || s == "HINTS" || s == "PATHS" || s == "PATH_SUFFIXES") {
      list = 0, search.config_only = true;
      into = s == "NAMES" ? &search.names : s == "CONFIGS" ? &search.configs : s == "HINTS" ? &search.hints
             : s == "PATHS" ? &search.paths : &search.suffixes;
    } else if (s == "REGISTRY_VIEW") list = 0, into = nullptr, ++k;
    else if (s.compare(0, 3, "NO_") == 0 && s != "NO_POLICY_SCOPE") {
      list = 0, into = nullptr, search.config_only = true;
      if (s == "NO_DEFAULT_PATH") search.no_default = true;
      else if (s == "NO_PACKAGE_ROOT_PATH") search.no_root = true;
      else if (s == "NO_CMAKE_PATH") search.no_cmake = true;
      else if (s == "NO_CMAKE_ENVIRONMENT_PATH") search.no_env = true;
      else if (s == "NO_SYSTEM_ENVIRONMENT_PATH") search.no_system_env = true;
      else if (s == "NO_CMAKE_SYSTEM_PATH") search.no_system = true;
      else if (s == "NO_CMAKE_PACKAGE_REGISTRY") search.no_registry = true;
    } else if (s == "GLOBAL" || s == "NO_POLICY_SCOPE" || s == "UNWIND_INCLUDE" || s == "BYPASS_PROVIDER") list = 0, into = nullptr;
    else if (into) into->push_back(s);
    else if (list == 1) comps.push_back(s);
    else if (list == 2) opt_comps.push_back(s);
  }
  if (search.names.empty()) search.names = {name};
  if (is_true_value(I.var(t, "CMAKE_DISABLE_FIND_PACKAGE_" + name).value_or(""))) {
    I.set_var(t, name + "_FOUND", "0");
    return;
  }
  if (is_true_value(I.var(t, "CMAKE_REQUIRE_FIND_PACKAGE_" + name).value_or(""))) required = true;
  // the variables the find module reads (set in the caller's scope, as CMake does); a call clears the last call's
  std::string base = name + "_FIND_";
  for (const char* v : {"REQUIRED", "QUIETLY", "VERSION", "VERSION_EXACT", "COMPONENTS", "VERSION_MAJOR", "VERSION_MINOR",
                        "VERSION_PATCH", "VERSION_TWEAK", "VERSION_COUNT"})
    I.unset_var(t, base + v);
  if (required) I.set_var(t, base + "REQUIRED", "1");
  if (quiet) I.set_var(t, base + "QUIETLY", "1");
  if (exact) I.set_var(t, base + "VERSION_EXACT", "1");
  if (!version.empty()) {
    I.set_var(t, base + "VERSION", version);
    static const char* const keys[] = {"MAJOR", "MINOR", "PATCH", "TWEAK"};
    std::size_t from = 0, count = 0;
    for (std::size_t k = 0; k < 4; ++k) {
      std::string part = "0";
      if (from <= version.size()) {
        std::size_t to = std::min(version.find('.', from), version.size());
        part = version.substr(from, to - from);
        from = to + 1, ++count;
      }
      I.set_var(t, base + "VERSION_" + keys[k], part);
    }
    I.set_var(t, base + "VERSION_COUNT", std::to_string(count));
  }
  std::string all;
  for (const std::string& x : comps) {
    all += (all.empty() ? "" : ";") + x;
    I.set_var(t, base + "REQUIRED_" + x, "1");
  }
  for (const std::string& x : opt_comps) all += (all.empty() ? "" : ";") + x;
  if (!all.empty()) I.set_var(t, base + "COMPONENTS", all);

  std::string path;
  config = config || search.config_only;
  const bool module_too = !config;
  std::vector<Candidate> found;
  auto run = [&](const std::string& script) {  // in the caller's scope, as if find_package's own file
    auto code = std::make_shared<Code>();
    std::string perr;
    if (!parse(script, "find_package", *code, perr)) err(perr);
    for (Cmd& x : code->cmds) x.line = c.line, x.shown = "find_package";  // as messages name the caller
    code->file = t.frames.back().code->file;
    enter_file(I, t, code, Frame::Include, t.frames.back().scope, I.dir_of(t), I.var(t, "CMAKE_CURRENT_LIST_FILE").value_or(""), c.line);
    t.frames.back().call_at.clear();  // the script is no entry of its own in a call stack
  };
  // FetchContent's redirect, and CMAKE_FIND_PACKAGE_PREFER_CONFIG, take config mode first
  bool config_first = config;
  if (!config) {
    const std::string redirects = I.var(t, "CMAKE_FIND_PACKAGE_REDIRECTS_DIR").value_or("");
    std::error_code ec;
    config_first = (!redirects.empty() && (std::filesystem::exists(redirects + "/" + lower_of(name) + "-config.cmake", ec) ||
                                           std::filesystem::exists(redirects + "/" + name + "Config.cmake", ec))) ||
                   is_true_value(I.var(t, "CMAKE_FIND_PACKAGE_PREFER_CONFIG").value_or(""));
    if (config_first) found = package_candidates(I, t, search);
    config_first = !found.empty();
  }
  if (!config_first) {
    for (const std::string& m : list_of(I, t, "CMAKE_MODULE_PATH")) {
      std::string p = I.abs_path(cur_source(I, t), m + "/Find" + name + ".cmake");
      std::string tmp;
      if (read_text(I, p, tmp)) {
        path = p;
        break;
      }
    }
    if (path.empty()) {
      if (std::optional<std::string> root = I.var(t, "CMAKE_ROOT"); root && !root->empty()) {
        std::string p = *root + "/Modules/Find" + name + ".cmake", tmp;
        if (read_text(I, p, tmp)) path = p;
      }
    }
  }
  if (path.empty()) {
    if (found.empty()) found = package_candidates(I, t, search);
    if (module_too) I.unset_var(t, name + "_FIND_NO_MODULE");
    else I.set_var(t, name + "_FIND_NO_MODULE", "1");
    run(config_script(name, found, version, exact, required, quiet));
    return;
  }
  std::string e;
  CodeP loaded = I.load_file(path, e);
  if (!loaded) err(e);
  auto code = std::make_shared<Code>(*loaded);
  Code check;
  std::string perr;
  const std::string outer = I.var(t, "CMAKE_FIND_PACKAGE_NAME").value_or("");
  I.set_var(t, "CMAKE_FIND_PACKAGE_NAME", name);
  if (!parse("_nfcast_find_package_check([[" + name + "]] " + (required ? "1" : "0") + " [[" + outer + "]])", "find_package", check, perr))
    err(perr);
  for (Cmd& x : check.cmds) {
    x.line = c.line;
    code->cmds.push_back(std::move(x));
  }
  enter_file(I, t, code, Frame::Include, t.frames.back().scope, I.dir_of(t), path, c.line);
}

// The check after a Find module ran: <Name>_FOUND (or the upper-case form) must be true when REQUIRED.
void b_find_package_check(Impl& I, Task& t, const Cmd&, Args& a) {
  need(a, 2, "find_package");
  const std::string& name = a[0];
  if (a.size() > 2 && !a[2].empty()) I.set_var(t, "CMAKE_FIND_PACKAGE_NAME", a[2]);
  else I.unset_var(t, "CMAKE_FIND_PACKAGE_NAME");
  bool found = false;
  for (const std::string& key : {name + "_FOUND", upper(name) + "_FOUND"}) {
    std::optional<std::string> v = I.var(t, key);
    if (v && is_true_value(*v)) found = true;
  }
  if (!found && a[1] == "1") err("Could not find " + name + " (the Find" + name + ".cmake module did not set " + name + "_FOUND).");
}

// cmake_initialize_per_config_variable(<PREFIX> <doc>): the cache entries <PREFIX> and <PREFIX>_<CONFIG> from <PREFIX>_INIT
// (CMake's own modules call it; FindCUDA does).
void b_initialize_per_config(Impl& I, Task& t, const Cmd&, Args& a) {
  need(a, 2, "cmake_initialize_per_config_variable");
  for (const char* config : {"", "_DEBUG", "_RELEASE", "_MINSIZEREL", "_RELWITHDEBINFO"}) {
    const std::string name = a[0] + config;
    if (!I.cache.count(name)) I.set_var(t, name, I.var(t, name + "_INIT").value_or(""));
  }
}

void b_separate_arguments(Impl& I, Task& t, const Cmd&, Args& a) {
  need(a, 1, "separate_arguments");
  if (a.size() == 1) {
    std::optional<std::string> v = I.var(t, a[0]);
    if (v) {
      std::string s = *v;
      std::replace(s.begin(), s.end(), ' ', ';');
      I.set_var(t, a[0], s);
    }
    return;
  }
  if (a.size() == 2 && (a[1] == "UNIX_COMMAND" || a[1] == "WINDOWS_COMMAND" || a[1] == "NATIVE_COMMAND")) {
    I.set_var(t, a[0], "");  // the arguments to separate were empty
    return;
  }
  need(a, 3, "separate_arguments");
  std::vector<std::string> out;
  std::string cur;
  bool any = false, in_q = false;
  char q = 0;
  const std::string& s = a[2];
  for (std::size_t k = 0; k < s.size(); ++k) {
    char c = s[k];
    if (in_q) {
      if (c == q) in_q = false;
      else if (c == '\\' && q == '"' && k + 1 < s.size()) cur += s[++k];
      else cur += c;
      continue;
    }
    if (c == '"' || c == '\'') {
      in_q = true;
      q = c;
      any = true;
      continue;
    }
    if (c == '\\' && k + 1 < s.size()) {
      cur += s[++k];
      any = true;
      continue;
    }
    if (c == ' ' || c == '\t') {
      if (any) out.push_back(cur);
      cur.clear();
      any = false;
      continue;
    }
    cur += c;
    any = true;
  }
  if (any) out.push_back(cur);
  I.set_var(t, a[0], State::join_list(out));
}

void b_site_name(Impl& I, Task& t, const Cmd&, Args& a) {
  need(a, 1, "site_name");
  char buf[256] = "localhost";
#if defined(__unix__) || defined(__APPLE__)
  gethostname(buf, sizeof buf - 1);
#endif
  I.set_var(t, a[0], buf);
}

}  // namespace

std::optional<std::string> State::get_property(PropScope scope, const std::string& object, const std::string& name) const {
  Impl& I = *impl_;
  int sc = static_cast<int>(scope);
  Dir* d = I.top_dir;
  if (scope == PropScope::Directory && !object.empty()) {
    d = I.find_dir(I.top_dir, object);
    if (!d) return std::nullopt;
  }
  if (scope == PropScope::Target && !I.find_target(object)) return std::nullopt;
  if (scope == PropScope::Cache && !I.cache.count(object)) return std::nullopt;
  if (scope == PropScope::Test && !d->tests.count(object)) return std::nullopt;
  return I.prop_get(sc, d, object, name, true);
}

void State::set_property(PropScope scope, const std::string& object, const std::string& name, const std::string& value) {
  Impl& I = *impl_;
  int sc = static_cast<int>(scope);
  if (scope == PropScope::Variable) {
    set(name, value);
    return;
  }
  Dir* d = I.top_dir;
  if (scope == PropScope::Directory && !object.empty()) {
    d = I.find_dir(I.top_dir, object);
    if (!d) throw std::runtime_error("nfcast-cmake: no directory " + object);
  }
  try {
    Props* p = sc == SD ? &d->props : props_for(I, nullptr, sc, object, d, true);
    (*p)[name] = value;
    if (sc == SC) apply_cache_prop(I, object, name, *p);
  } catch (const CmdError& e) {
    throw std::runtime_error("nfcast-cmake: " + e.msg);
  }
}

void register_builtins(Impl& I) {
  auto& b = I.builtins;
  b["set"] = b_set;
  b["unset"] = b_unset;
  b["option"] = b_option;
  b["mark_as_advanced"] = b_mark_as_advanced;
  b["message"] = b_message;
  b["math"] = b_math;
  b["string"] = b_string;
  b["list"] = b_list;
  b["cmake_parse_arguments"] = b_cmake_parse_arguments;
  b["source_group"] = b_source_group;
  b["target_precompile_headers"] = b_target_precompile_headers;
  b["cmake_host_system_information"] = b_cmake_host_system_information;
  b["include"] = b_include;
  b["try_compile"] = b_try_compile;
  b["export"] = b_export;
  b["build_command"] = b_build_command;
  b["try_run"] = b_try_run;
  b["add_subdirectory"] = b_add_subdirectory;
  b["cmake_language"] = b_cmake_language;
  b["cmake_minimum_required"] = b_cmake_minimum_required;
  b["cmake_policy"] = b_cmake_policy;
  b["project"] = b_project;
  b["set_property"] = b_set_property;
  b["get_property"] = b_get_property;
  b["define_property"] = b_define_property;
  b["get_cmake_property"] = b_get_cmake_property;
  b["set_target_properties"] = b_set_target_properties;
  b["get_target_property"] = b_get_target_property;
  b["set_directory_properties"] = b_set_directory_properties;
  b["get_directory_property"] = b_get_directory_property;
  b["set_source_files_properties"] = b_set_source_files_properties;
  b["get_source_file_property"] = b_get_source_file_property;
  b["set_tests_properties"] = b_set_tests_properties;
  b["get_test_property"] = b_get_test_property;
  b["add_executable"] = b_add_executable;
  b["add_library"] = b_add_library;
  b["add_custom_target"] = b_add_custom_target;
  b["add_custom_command"] = b_add_custom_command;
  b["add_dependencies"] = b_add_dependencies;
  b["add_test"] = b_add_test;
  b["enable_testing"] = b_enable_testing;
  b["enable_language"] = b_enable_language;
  b["install"] = b_install;
  b["target_include_directories"] = b_target_include_directories;
  b["target_compile_definitions"] = b_target_compile_definitions;
  b["target_compile_options"] = b_target_compile_options;
  b["target_compile_features"] = b_target_compile_features;
  b["target_link_options"] = b_target_link_options;
  b["target_link_directories"] = b_target_link_directories;
  b["target_link_libraries"] = b_target_link_libraries;
  b["target_sources"] = b_target_sources;
  b["include_directories"] = b_include_directories;
  b["add_compile_definitions"] = b_add_compile_definitions;
  b["add_compile_options"] = b_add_compile_options;
  b["add_link_options"] = b_add_link_options;
  b["add_definitions"] = b_add_definitions;
  b["link_directories"] = b_link_directories;
  b["link_libraries"] = b_link_libraries;
  b["file"] = b_file;
  b["configure_file"] = b_configure_file;
  b["get_filename_component"] = b_get_filename_component;
  b["find_program"] = b_find_program;
  b["find_library"] = b_find_library;
  b["find_path"] = b_find_path;
  b["find_file"] = b_find_file;
  b["find_package"] = b_find_package;
  b["_nfcast_find_package_check"] = b_find_package_check;
  b["_nfcast_find_package_config_check"] = b_find_package_config_check;
  b["separate_arguments"] = b_separate_arguments;
  b["cmake_initialize_per_config_variable"] = b_initialize_per_config;
  b["site_name"] = b_site_name;
  register_process_builtins(I);
}

}  // namespace cmake
}  // namespace nfcast
