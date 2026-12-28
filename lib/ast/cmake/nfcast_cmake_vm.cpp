// nfcast-cmake: variables, argument expansion, if() conditions, frames, tasks and the scheduler, and the State API.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <cstring>
#include <fstream>
#include <sstream>

#include "nfcast_cmake_impl.hpp"

#if defined(__unix__) || defined(__APPLE__)
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace nfcast {
namespace cmake {

// ---- variables -----------------------------------------------------------------------------------------------------
std::optional<std::string> Impl::get(const Scope& s, const std::string& name) const {
  const Slot* sl = s.find(name);
  if (sl) {
    if (sl->kind == Slot::Value) return sl->v;
    if (sl->kind == Slot::Gone) return std::nullopt;
    if (sl->kind == Slot::Live) return sl->live->get ? sl->live->get() : std::string();
  }
  auto c = cache.find(name);
  if (c != cache.end()) return c->second.value;
  return std::nullopt;
}

ScopeP Impl::new_layer(const ScopeP& parent, TaskId owner, bool snapshot) {
  ScopeP s = std::make_shared<Scope>();
  s->parent = parent;
  s->owner = owner;
  if (snapshot)
    for (Scope* a = parent.get(); a; a = a->parent.get()) a->snapshots.push_back(s);
  return s;
}

void Impl::write(TaskId writer, Scope& s, const std::string& name, std::optional<std::string> value) {
  if (s.overlay) {  // a deferred command writes its frame's layer; it reads its own write from there from now on
    s.vars.erase(name);
    write(writer, *s.parent, name, std::move(value));
    return;
  }
  // An async task that looks through S keeps the value it started with.
  if (!s.snapshots.empty()) {
    const Slot* before = nullptr;
    bool looked = false;
    auto& snaps = s.snapshots;
    for (std::size_t k = 0; k < snaps.size();) {
      ScopeP c = snaps[k].lock();
      if (!c) {
        snaps[k] = snaps.back();
        snaps.pop_back();
        continue;
      }
      ++k;
      if (c->owner == writer) continue;
      bool shadowed = false;
      for (Scope* l = c.get(); l && l != &s; l = l->parent.get())
        if (l->vars.count(name)) {
          shadowed = true;
          break;
        }
      if (shadowed) continue;
      if (!looked) {
        before = s.find(name);
        looked = true;
      }
      Slot keep;
      if (!before) keep.kind = Slot::Unset;
      else if (before->kind == Slot::Live) keep.v = before->live->get ? before->live->get() : std::string();
      else keep = *before;
      c->vars[name] = keep;
    }
  }
  auto it = s.vars.find(name);
  if (value) {
    if (it != s.vars.end() && it->second.kind == Slot::Live) {
      if (!it->second.live->set) throw CmdError{"variable " + name + " is read-only"};
      it->second.live->set(*value);
      return;
    }
    Slot& sl = s.vars[name];
    sl.kind = Slot::Value;
    sl.v = std::move(*value);
    sl.live.reset();
  } else if (s.parent) {
    Slot& sl = s.vars[name];
    sl.kind = Slot::Unset;
    sl.v.clear();
    sl.live.reset();
  } else if (it != s.vars.end()) {
    s.vars.erase(it);
  }
}

namespace {

// S (a frame's layer) sends NAME to the scope below it: the task's outbox when S is the task's bottom layer or the top scope.
void propagate_from(Impl& I, Task& t, Scope* S, const std::string& name, const std::optional<std::string>& v) {
  if (S == t.bottom.get() || !S->parent) {
    t.outbox.emplace_back(name, v);
    return;
  }
  if (!S->vars.count(name)) {  // the callee keeps seeing its own value, as with CMake's copied scopes
    const Slot* sl = S->find(name);
    Slot keep;
    if (!sl) keep.kind = Slot::Unset;
    else if (sl->kind == Slot::Live) keep.v = sl->live->get ? sl->live->get() : std::string();
    else keep = *sl;
    S->vars[name] = keep;
  }
  Scope* P = S->parent.get();
  I.write(t.id, *P, name, v);
  if (P == t.bottom.get()) t.outbox.emplace_back(name, v);
}

bool name_char(char c) {
  return std::isalnum(static_cast<unsigned char>(c)) || c == '/' || c == '_' || c == '.' || c == '+' || c == '-';
}

}  // namespace

void Impl::set_parent(Task& t, const std::string& name, std::optional<std::string> v) {
  Scope* S = scope_of(t);
  while (S->overlay) S = S->parent.get();
  propagate_from(*this, t, S, name, v);
}

// ---- expansion -------------------------------------------------------------------------------------------------------
namespace {

struct Expander {
  Impl& I;
  Task* t;
  const Scope& s;
  const std::string& r;
  bool quoted;
  int line;
  std::vector<Impl::Look>* rec;
  std::size_t p = 0;
  int depth = 0;

  [[noreturn]] void bad(const std::string& msg) { throw CmdError{msg}; }

  std::string lookup(int kind, const std::string& name) {
    if (rec && !(kind == 0 && name == "CMAKE_CURRENT_LIST_LINE")) rec->push_back(Impl::Look{kind, name, depth});
    if (kind == 1) {
      const char* e = std::getenv(name.c_str());
      return e ? e : "";
    }
    if (kind == 2) {
      auto c = I.cache.find(name);
      return c == I.cache.end() ? "" : c->second.value;
    }
    if (name == "CMAKE_CURRENT_LIST_LINE" && !s.find(name)) return std::to_string(line);
    std::optional<std::string> v = I.get(s, name);
    return v ? *v : "";
  }

  // At "${", "$ENV{" or "$CACHE{": the variable's value.
  std::string ref() {
    int kind = 0;
    if (r.compare(p, 2, "${") == 0) p += 2;
    else if (r.compare(p, 5, "$ENV{") == 0) p += 5, kind = 1;
    else p += 7, kind = 2;
    std::string name;
    ++depth;
    for (;;) {
      if (p >= r.size()) bad("There is an unterminated variable reference.");
      char c = r[p];
      if (c == '}') {
        ++p;
        break;
      }
      if (c == '$' && (r.compare(p, 2, "${") == 0 || r.compare(p, 5, "$ENV{") == 0 || r.compare(p, 7, "$CACHE{") == 0)) {
        name += ref();
        continue;
      }
      if (c == '\\' && p + 1 < r.size()) {
        char d = r[p + 1];
        p += 2;
        if (d == 't') name += '\t';
        else if (d == 'n') name += '\n';
        else if (d == 'r') name += '\r';
        else if (d == ';') name += ';';
        else name += d;
        continue;
      }
      if (!name_char(c)) bad(std::string("Syntax error in cmake code: invalid character '") + c + "' in a variable name");
      name += c;
      ++p;
    }
    --depth;
    return lookup(kind, name);
  }

  std::string run() {
    std::string out;
    out.reserve(r.size());
    while (p < r.size()) {
      char c = r[p];
      if (c == '\\') {
        if (p + 1 >= r.size()) bad("Syntax error in cmake code: a backslash at the end of an argument");
        char d = r[p + 1];
        if (quoted && d == '\n') {
          p += 2;
          continue;
        }
        if (quoted && d == '\r' && p + 2 < r.size() && r[p + 2] == '\n') {
          p += 3;
          continue;
        }
        p += 2;
        if (d == 't') out += '\t';
        else if (d == 'n') out += '\n';
        else if (d == 'r') out += '\r';
        else if (d == ';') out += "\\;";
        else if (d == '0') out += '\0';
        else if (std::isalnum(static_cast<unsigned char>(d))) bad(std::string("Invalid escape sequence \\") + d);
        else out += d;
        continue;
      }
      if (c == '$' && (r.compare(p, 2, "${") == 0 || r.compare(p, 5, "$ENV{") == 0 || r.compare(p, 7, "$CACHE{") == 0)) {
        out += ref();
        continue;
      }
      out += c;
      ++p;
    }
    return out;
  }
};

}  // namespace

std::string Impl::expand_text(Task* t, const Scope& s, const std::string& raw, bool quoted, int line, std::vector<Look>* rec) {
  if (raw.find_first_of("\\$") == std::string::npos) return raw;
  Expander e{*this, t, s, raw, quoted, line, rec};
  return e.run();
}

void Impl::expand_arg(Task& t, const Arg& a, int line, std::vector<ExpandedArg>& out, std::vector<Look>* rec) {
  const Scope& s = *scope_of(t);
  if (a.kind == Arg::Bracket) {
    out.push_back(ExpandedArg{a.text, true});
  } else if (a.kind == Arg::Quoted) {
    out.push_back(ExpandedArg{expand_text(&t, s, a.text, true, line, rec), true});
  } else {
    std::string v = expand_text(&t, s, a.text, false, line, rec);
    if (v.find(';') == std::string::npos && v.find('\\') == std::string::npos) {
      if (!v.empty()) out.push_back(ExpandedArg{std::move(v), false});
      return;
    }
    for (std::string& e : State::split_list(v)) out.push_back(ExpandedArg{std::move(e), false});
  }
}

std::vector<ExpandedArg> Impl::expand_args(Task& t, const Cmd& c) {
  std::vector<ExpandedArg> out;
  for (const Arg& a : c.args) expand_arg(t, a, c.line, out);
  return out;
}

// ---- if() ------------------------------------------------------------------------------------------------------------
namespace {

bool iequals(const std::string& a, const char* b) {
  std::size_t n = std::strlen(b);
  if (a.size() != n) return false;
  for (std::size_t k = 0; k < n; ++k)
    if (std::toupper(static_cast<unsigned char>(a[k])) != b[k]) return false;
  return true;
}

// 1: a true constant, 0: a false one, -1: not a constant
int constant(const std::string& v) {
  if (v.empty()) return 0;
  if (v == "1" || iequals(v, "ON") || iequals(v, "YES") || iequals(v, "TRUE") || iequals(v, "Y")) return 1;
  if (v == "0" || iequals(v, "OFF") || iequals(v, "NO") || iequals(v, "FALSE") || iequals(v, "N") ||
      iequals(v, "IGNORE") || iequals(v, "NOTFOUND"))
    return 0;
  if (v.size() >= 9 && iequals(v.substr(v.size() - 9), "-NOTFOUND")) return 0;
  std::optional<double> d = number(v);
  if (d) return *d != 0;
  return -1;
}

std::vector<long long> version_parts(const std::string& v) {
  std::vector<long long> out;
  std::size_t p = 0;
  while (p < v.size()) {
    if (!std::isdigit(static_cast<unsigned char>(v[p]))) break;
    long long n = 0;
    while (p < v.size() && std::isdigit(static_cast<unsigned char>(v[p]))) n = n * 10 + (v[p++] - '0');
    out.push_back(n);
    if (p < v.size() && v[p] == '.') ++p;
    else break;
  }
  return out;
}

int version_cmp(const std::string& a, const std::string& b) {
  std::vector<long long> x = version_parts(a), y = version_parts(b);
  std::size_t n = std::max(x.size(), y.size());
  for (std::size_t k = 0; k < n; ++k) {
    long long p = k < x.size() ? x[k] : 0, q = k < y.size() ? y[k] : 0;
    if (p != q) return p < q ? -1 : 1;
  }
  return 0;
}

bool file_exists(const std::string& p, int what) {  // 0 exists, 1 directory, 2 symlink, 3 readable, 4 writable, 5 executable
#if defined(__unix__) || defined(__APPLE__)
  struct stat st;
  if (what == 2) return lstat(p.c_str(), &st) == 0 && S_ISLNK(st.st_mode);
  if (stat(p.c_str(), &st) != 0) return false;
  if (what == 1) return S_ISDIR(st.st_mode);
  if (what == 3) return access(p.c_str(), R_OK) == 0;
  if (what == 4) return access(p.c_str(), W_OK) == 0;
  if (what == 5) return access(p.c_str(), X_OK) == 0;
  return true;
#else
  std::ifstream f(p);
  return what == 0 && f.good();
#endif
}

struct Cond {
  Impl& I;
  Task& t;

  bool kw(const ExpandedArg& a, const char* k) const { return !a.quoted && a.v == k; }
  static ExpandedArg res(bool b) { return ExpandedArg{b ? "1" : "0", true}; }

  std::optional<std::string> var(const std::string& n) { return I.var(t, n); }
  std::string deref(const ExpandedArg& a) {
    if (a.quoted) return a.v;
    std::optional<std::string> v = var(a.v);
    return v ? *v : a.v;
  }
  bool boolean(const ExpandedArg& a) {
    int c = constant(a.v);
    if (c >= 0) return c == 1;
    if (a.quoted) return false;
    std::optional<std::string> v = var(a.v);
    return v && !is_off(*v);
  }

  bool unary(const std::string& op, const std::string& x) {
    if (op == "EXISTS") return !x.empty() && file_exists(x, 0);
    if (op == "IS_DIRECTORY") return !x.empty() && file_exists(x, 1);
    if (op == "IS_SYMLINK") return !x.empty() && file_exists(x, 2);
    if (op == "IS_READABLE") return !x.empty() && file_exists(x, 3);
    if (op == "IS_WRITABLE") return !x.empty() && file_exists(x, 4);
    if (op == "IS_EXECUTABLE") return !x.empty() && file_exists(x, 5);
    if (op == "IS_ABSOLUTE") return !x.empty() && (x[0] == '/' || (x.size() > 2 && x[1] == ':' && (x[2] == '/' || x[2] == '\\')));
    if (op == "COMMAND") {
      std::string l = lower(x);
      return I.functions.count(l) || I.builtins.count(l) || I.host_cmds.count(l);
    }
    if (op == "TARGET") return I.find_target(x) != nullptr;
    if (op == "TEST") {
      for (auto& d : I.dirs)
        if (d->tests.count(x)) return true;
      return false;
    }
    if (op == "POLICY") return x.size() == 7 && x.compare(0, 3, "CMP") == 0;
    // DEFINED
    if (x.compare(0, 4, "ENV{") == 0 && x.back() == '}') return std::getenv(x.substr(4, x.size() - 5).c_str()) != nullptr;
    if (x.compare(0, 6, "CACHE{") == 0 && x.back() == '}') return I.cache.count(x.substr(6, x.size() - 7)) != 0;
    return var(x).has_value();
  }

  bool binary(const std::string& op, const ExpandedArg& a, const ExpandedArg& b) {
    if (op == "MATCHES") {
      std::string l = deref(a);
      Regex re;
      if (!re.compile(b.v)) throw CmdError{"Regular expression \"" + b.v + "\" cannot compile"};
      Regex::Match m;
      bool ok = re.search(l, m);
      for (int k = 0; k < Regex::max_groups; ++k) {
        std::string n = "CMAKE_MATCH_" + std::to_string(k);
        if (ok && m.matched(k)) I.set_var(t, n, m.str(l, k));
        else if (var(n)) I.unset_var(t, n);
      }
      I.set_var(t, "CMAKE_MATCH_COUNT", ok ? std::to_string(m.groups - 1) : "0");
      return ok;
    }
    if (op == "IN_LIST") {
      std::string l = deref(a);
      std::optional<std::string> lv = var(b.v);
      if (!lv) return false;
      for (const std::string& e : State::split_list(*lv, true))
        if (e == l) return true;
      return false;
    }
    std::string l = deref(a), r = deref(b);
    if (op == "LESS" || op == "GREATER" || op == "EQUAL" || op == "LESS_EQUAL" || op == "GREATER_EQUAL") {
      std::optional<double> x = number(l), y = number(r);
      if (!x || !y) return false;
      if (op == "LESS") return *x < *y;
      if (op == "GREATER") return *x > *y;
      if (op == "EQUAL") return *x == *y;
      if (op == "LESS_EQUAL") return *x <= *y;
      return *x >= *y;
    }
    if (op == "STRLESS") return l < r;
    if (op == "STRGREATER") return l > r;
    if (op == "STREQUAL") return l == r;
    if (op == "STRLESS_EQUAL") return l <= r;
    if (op == "STRGREATER_EQUAL") return l >= r;
    if (op == "PATH_EQUAL") return l == r;
    if (op == "IS_NEWER_THAN") {
#if defined(__unix__) || defined(__APPLE__)
      struct stat x, y;
      if (stat(l.c_str(), &x) != 0 || stat(r.c_str(), &y) != 0) return true;
      return x.st_mtime >= y.st_mtime;
#else
      return true;
#endif
    }
    int c = version_cmp(l, r);
    if (op == "VERSION_LESS") return c < 0;
    if (op == "VERSION_GREATER") return c > 0;
    if (op == "VERSION_EQUAL") return c == 0;
    if (op == "VERSION_LESS_EQUAL") return c <= 0;
    return c >= 0;
  }

  bool eval(std::vector<ExpandedArg> a) {
    // parentheses
    for (std::size_t k = 0; k < a.size(); ++k) {
      if (!kw(a[k], "(")) continue;
      int depth = 0;
      std::size_t e = k;
      for (; e < a.size(); ++e) {
        if (kw(a[e], "(")) ++depth;
        else if (kw(a[e], ")") && --depth == 0) break;
      }
      if (e >= a.size()) throw CmdError{"mismatched parenthesis in condition"};
      bool r = eval(std::vector<ExpandedArg>(a.begin() + static_cast<long>(k) + 1, a.begin() + static_cast<long>(e)));
      a.erase(a.begin() + static_cast<long>(k) + 1, a.begin() + static_cast<long>(e) + 1);
      a[k] = res(r);
    }
    static const char* unaries[] = {"EXISTS", "COMMAND", "DEFINED", "TARGET", "TEST", "POLICY", "IS_DIRECTORY",
                                    "IS_ABSOLUTE", "IS_SYMLINK", "IS_READABLE", "IS_WRITABLE", "IS_EXECUTABLE"};
    for (std::size_t k = 0; k + 1 < a.size(); ++k) {
      for (const char* u : unaries)
        if (kw(a[k], u)) {
          bool r = unary(u, a[k + 1].v);
          a.erase(a.begin() + static_cast<long>(k) + 1);
          a[k] = res(r);
          break;
        }
    }
    static const char* binaries[] = {"MATCHES", "LESS", "GREATER", "EQUAL", "LESS_EQUAL", "GREATER_EQUAL", "STRLESS",
                                     "STRGREATER", "STREQUAL", "STRLESS_EQUAL", "STRGREATER_EQUAL", "VERSION_LESS",
                                     "VERSION_GREATER", "VERSION_EQUAL", "VERSION_LESS_EQUAL", "VERSION_GREATER_EQUAL",
                                     "IN_LIST", "PATH_EQUAL", "IS_NEWER_THAN"};
    // if($ENV{UNSET} MATCHES x): nothing is left of "MATCHES", and CMake takes "MATCHES x" for false. (After NOT, AND or
    // OR that word is the left operand, as for any binary operator.)
    if (a.size() > 1 && kw(a[0], "MATCHES") && !(a.size() > 2 && kw(a[1], "MATCHES"))) {
      a.erase(a.begin() + 1);
      a[0] = res(false);
    }
    for (std::size_t k = 0; k + 2 < a.size();) {
      const char* op = nullptr;
      for (const char* b : binaries)
        if (kw(a[k + 1], b)) op = b;
      if (!op) {
        ++k;
        continue;
      }
      bool r = binary(op, a[k], a[k + 2]);
      a.erase(a.begin() + static_cast<long>(k) + 1, a.begin() + static_cast<long>(k) + 3);
      a[k] = res(r);
    }
    for (std::size_t k = a.size(); k-- > 0;) {
      if (k + 1 < a.size() && kw(a[k], "NOT")) {
        bool r = !boolean(a[k + 1]);
        a.erase(a.begin() + static_cast<long>(k) + 1);
        a[k] = res(r);
      }
    }
    for (std::size_t k = 0; k + 2 < a.size();) {
      bool is_and = kw(a[k + 1], "AND"), is_or = kw(a[k + 1], "OR");
      if (!is_and && !is_or) {
        ++k;
        continue;
      }
      bool l = boolean(a[k]), r = boolean(a[k + 2]);
      a.erase(a.begin() + static_cast<long>(k) + 1, a.begin() + static_cast<long>(k) + 3);
      a[k] = res(is_and ? (l && r) : (l || r));
    }
    if (a.empty()) return false;
    if (a.size() != 1) {
      std::string all;
      for (const ExpandedArg& e : a) all += (all.empty() ? "" : " ") + std::string(e.quoted ? "\"" : "") + e.v + (e.quoted ? "\"" : "");
      throw CmdError{"if given arguments:\n\n    " + all + "\n\n  Unknown arguments specified"};
    }
    return boolean(a[0]);
  }
};

}  // namespace

int compare_versions(const std::string& a, const std::string& b) { return version_cmp(a, b); }

bool Impl::condition(Task& t, std::vector<ExpandedArg> args) {
  Cond c{*this, t};
  return c.eval(std::move(args));
}

// ---- messages -------------------------------------------------------------------------------------------------------
void Impl::message(MessageLevel lv, const std::string& text) {
  if (st->on_message) {
    st->on_message(lv, text);
    return;
  }
  switch (lv) {
    case MessageLevel::Verbose:
    case MessageLevel::Debug:
    case MessageLevel::Trace: return;
    case MessageLevel::Status:
    case MessageLevel::CheckStart:
    case MessageLevel::CheckPass:
    case MessageLevel::CheckFail:
      std::fwrite(text.data(), 1, text.size(), stdout);
      std::fflush(stdout);
      return;
    default:
      std::fflush(stdout);
      std::fwrite(text.data(), 1, text.size(), stderr);
      std::fflush(stderr);
  }
}

namespace {

// CMake's cmDocumentationFormatter: the text of a warning or an error, as paragraphs indented by two and filled to 77
// columns, two spaces after a sentence; a line that starts with a space is kept as it is.
void print_column(std::string& os, const std::string& text) {
  const std::ptrdiff_t indent = 2, width = 77 - indent;
  bool new_sentence = false, first_line = true;
  std::ptrdiff_t column = 0;
  auto to_space = [](const char* p) {
    while (*p && *p != ' ' && *p != '\n') ++p;
    return p;
  };
  auto skip_spaces = [](const char* p) {
    while (*p == ' ') ++p;
    return p;
  };
  for (const char *l = text.c_str(), *r = to_space(text.c_str()); *l; l = skip_spaces(r), r = to_space(l)) {
    if (r - l < width - column - static_cast<std::ptrdiff_t>(new_sentence)) {
      if (r > l) {
        if (column) {
          os += new_sentence ? "  " : " ";
          column += 1 + static_cast<std::ptrdiff_t>(new_sentence);
        } else if (!first_line) {
          os += std::string(static_cast<std::size_t>(indent), ' ');
        }
        os.append(l, static_cast<std::size_t>(r - l));
        new_sentence = *(r - 1) == '.';
      }
      if (*r == '\n') {
        os += '\n';
        ++r;
        column = 0;
        first_line = false;
      } else {
        column += r - l;
      }
    } else {
      os += '\n';
      first_line = false;
      if (r > l) {
        os += std::string(static_cast<std::size_t>(indent), ' ');
        os.append(l, static_cast<std::size_t>(r - l));
        column = r - l;
        new_sentence = *(r - 1) == '.';
      } else {
        column = 0;
      }
    }
  }
}

std::string formatted(const std::string& text) {
  std::string os;
  std::size_t p = 0;
  while (p < text.size()) {
    std::string pre;
    while (p < text.size() && text[p] == ' ') {
      while (p < text.size() && text[p] != '\n') pre += text[p++];
      if (p < text.size()) {
        ++p;
        pre += '\n';
      }
    }
    if (!pre.empty()) {
      bool nl = true;
      for (char c : pre) {
        if (nl && c != '\n') os += "  ";
        os += c;
        nl = c == '\n';
      }
      os += '\n';
    }
    std::string para;
    while (p < text.size() && text[p] != '\n') para += text[p++];
    if (p < text.size()) {
      ++p;
      para += '\n';
    }
    // a paragraph that is only a newline adds nothing: the blank line after the paragraph before it is the one CMake
    // prints (no indented blank line)
    if (!para.empty() && para != "\n") {
      os += "  ";
      print_column(os, para);
      os += '\n';
    }
  }
  return os;
}

}  // namespace

std::string Impl::where(const Task& t) const {
  if (!t.cur_code || t.cur_idx < 0) return "<host>";
  std::string f = t.cur_code->file;
  if (top_dir && f.size() > top_dir->source.size() + 1 && f.compare(0, top_dir->source.size(), top_dir->source) == 0 &&
      f[top_dir->source.size()] == '/')
    f = f.substr(top_dir->source.size() + 1);
  const Cmd& c = t.cur_code->cmds[static_cast<std::size_t>(t.cur_idx)];
  return f + ":" + std::to_string(c.line) + " (" + (c.shown.empty() ? c.orig : c.shown) + ")";
}

std::string Impl::stack_lines(const Task& t) const {
  if (t.stack_override) return *t.stack_override;
  std::string out;
  for (std::size_t k = t.frames.size(); k-- > 0;) {
    const Frame& f = t.frames[k];
    if (f.kind == Frame::File || f.kind == Frame::Directory) return out;
    if (!f.call_at.empty()) out += "  " + f.call_at + "\n";
  }
  return out + t.outer_stack;  // a region: the lines of the task it runs for
}

std::string Impl::call_stack(const Task& t) const {
  std::string out = stack_lines(t);
  return out.empty() ? out : "Call Stack (most recent call first):\n" + out;
}

void Impl::emit(MessageLevel lv, Task* t, const std::string&, const std::string& text) {
  if (!t) {
    emit_at(lv, "<host>", std::string(), text);
    return;
  }
  emit_at(lv, where(*t), stack_lines(*t), text);
}

void Impl::emit_at(MessageLevel lv, const std::string& at, const std::string& stack, const std::string& text) {
  std::string body = formatted(text) + (stack.empty() ? stack : "Call Stack (most recent call first):\n" + stack);
  switch (lv) {
    case MessageLevel::Notice: message(lv, text + "\n"); break;
    case MessageLevel::Status:
    case MessageLevel::Verbose:
    case MessageLevel::Debug:
    case MessageLevel::Trace:
    case MessageLevel::CheckStart: message(lv, "-- " + text + "\n"); break;
    case MessageLevel::CheckPass:
    case MessageLevel::CheckFail: message(lv, "-- " + text + "\n"); break;
    case MessageLevel::Warning: message(lv, "CMake Warning at " + at + ":\n" + body + "\n\n"); break;
    case MessageLevel::AuthorWarning:
      message(lv, "CMake Warning (dev) at " + at + ":\n" + body +
                      "This warning is for project developers.  Use -Wno-dev to suppress it.\n\n");
      break;
    case MessageLevel::Deprecation: message(lv, "CMake Deprecation Warning at " + at + ":\n" + body + "\n\n"); break;
    case MessageLevel::SendError:
    case MessageLevel::FatalError: message(lv, "CMake Error at " + at + ":\n" + body + "\n\n"); break;
  }
}

// ---- files ----------------------------------------------------------------------------------------------------------
CodeP Impl::load_file(const std::string& path, std::string& err) {
  std::string src;
  bool ok;
  if (st->read_file) {
    ok = st->read_file(path, src);
  } else {
    std::ifstream f(path, std::ios::binary);
    ok = f.good();
    if (ok) {
      std::ostringstream ss;
      ss << f.rdbuf();
      src = ss.str();
    }
  }
  if (!ok) {
    err = "cannot read " + path;
    return nullptr;
  }
  auto code = std::make_shared<Code>();
  if (!parse(src, path, *code, err)) return nullptr;
  return code;
}

// ---- tasks ----------------------------------------------------------------------------------------------------------
Task* Impl::new_task(const std::string& name) {
  auto t = std::make_unique<Task>();
  t->id = next_id++;
  t->name = name;
  Task* raw = t.get();
  tasks[raw->id] = std::move(t);
  return raw;
}

void Impl::push_code(Task& t, CodeP code, Frame::Kind kind, ScopeP scope, Dir* dir) {
  Frame f;
  f.kind = kind;
  f.end = static_cast<int>(code->cmds.size());
  f.code = std::move(code);
  f.scope = std::move(scope);
  f.dir = dir;
  t.frames.push_back(std::move(f));
}

namespace {

std::string list_join(const std::vector<std::string>& v, std::size_t from = 0) {
  std::string out;
  for (std::size_t k = from; k < v.size(); ++k) {
    if (k > from) out += ';';
    out += v[k];
  }
  return out;
}

// A macro body with its parameters replaced in the arguments' text, as CMake does.
CodeP macro_body(const Function& fn, const std::vector<std::string>& args) {
  std::vector<std::pair<std::string, std::string>> subs;
  for (std::size_t k = 0; k < fn.params.size(); ++k) subs.emplace_back("${" + fn.params[k] + "}", args[k]);
  subs.emplace_back("${ARGC}", std::to_string(args.size()));
  subs.emplace_back("${ARGV}", list_join(args));
  subs.emplace_back("${ARGN}", list_join(args, fn.params.size()));
  for (std::size_t k = 0; k < args.size(); ++k) subs.emplace_back("${ARGV" + std::to_string(k) + "}", args[k]);
  auto code = std::make_shared<Code>();
  code->file = fn.code->file;
  for (int k = fn.begin; k < fn.end; ++k) {
    Cmd c = fn.code->cmds[static_cast<std::size_t>(k)];
    if (c.match >= 0) c.match -= fn.begin;
    if (c.end >= 0) c.end -= fn.begin;
    for (Arg& a : c.args) {
      if (a.kind == Arg::Bracket || a.text.find("${") == std::string::npos) continue;
      std::string out;
      std::size_t p = 0;
      while (p < a.text.size()) {
        bool hit = false;
        if (a.text.compare(p, 2, "${") == 0)
          for (auto& s : subs)
            if (a.text.compare(p, s.first.size(), s.first) == 0) {
              out += s.second;
              p += s.first.size();
              hit = true;
              break;
            }
        if (!hit) out += a.text[p++];
      }
      a.text = out;
    }
    lower_args(c.args);
    code->cmds.push_back(std::move(c));
  }
  return code;
}

}  // namespace

void Impl::invoke(Task& t, const std::string& name, std::vector<std::string> args, int line) {
  std::string l = lower(name);
  auto fi = functions.find(l);
  if (fi != functions.end()) {
    const Function fn = fi->second;  // a copy: the body may redefine it
    if (t.base_depth + static_cast<int>(t.frames.size()) >= depth_limit) throw CmdError{"Maximum recursion depth of " + std::to_string(depth_limit) + " exceeded"};
    if (args.size() < fn.params.size())
      throw CmdError{(fn.macro ? "Macro" : "Function") + std::string(" invoked with incorrect arguments for ") +
                     (fn.macro ? "macro" : "function") + " named: " + fn.name};
    Dir* d = dir_of(t);
    if (fn.macro) {
      CodeP body = macro_body(fn, args);
      std::string at = where(t);
      push_code(t, body, Frame::Macro, t.frames.back().scope, d);
      t.frames.back().call_line = line;
      t.frames.back().call_at = std::move(at);
      return;
    }
    ScopeP layer = new_layer(t.frames.back().scope, t.id, false);
    auto put = [&](const std::string& n, const std::string& v) {
      Slot& s = layer->vars[n];
      s.kind = Slot::Value;
      s.v = v;
    };
    put("ARGC", std::to_string(args.size()));
    put("ARGV", list_join(args));
    put("ARGN", list_join(args, fn.params.size()));
    for (std::size_t k = 0; k < args.size(); ++k) put("ARGV" + std::to_string(k), args[k]);
    for (std::size_t k = 0; k < fn.params.size(); ++k) put(fn.params[k], args[k]);
    put("CMAKE_CURRENT_FUNCTION", fn.name);
    put("CMAKE_CURRENT_FUNCTION_LIST_FILE", fn.code->file);
    {
      std::size_t sl = fn.code->file.rfind('/');
      put("CMAKE_CURRENT_FUNCTION_LIST_DIR", sl == std::string::npos ? std::string(".") : fn.code->file.substr(0, sl));
    }
    Frame f;
    f.kind = Frame::Function;
    f.code = fn.code;
    f.pc = fn.begin;
    f.end = fn.end;
    f.scope = layer;
    f.dir = d;
    f.fn_name = fn.name;
    f.call_line = line;
    f.call_at = where(t);
    t.frames.push_back(std::move(f));
    return;
  }
  auto hi = host_cmds.find(l);
  if (hi != host_cmds.end()) {
    Command cmd = hi->second;
    Call call(st, &t, name, std::move(args));
    Reply r = cmd(call);
    if (r.kind == Reply::Error) throw CmdError{r.message};
    if (r.kind == Reply::Suspend) t.st = Task::WaitHost;
    return;
  }
  auto bi = builtins.find(l);
  if (bi != builtins.end()) {
    static const Cmd none;
    const Cmd& c = t.cur_code && t.cur_idx >= 0 ? t.cur_code->cmds[static_cast<std::size_t>(t.cur_idx)] : none;
    bi->second(*this, t, c, args);
    return;
  }
  throw CmdError{"Unknown CMake command \"" + name + "\"."};
}

void Impl::pop_frame(Task& t) {
  Frame& f = t.frames.back();
  if (f.kind == Frame::Block && f.block_vars)
    for (const std::string& n : f.block_propagate) propagate_from(*this, t, f.scope.get(), n, get(*f.scope, n));
  for (auto& r : f.restore) restore_slot(*f.scope, r.first, r.second);
  // a frame that ends inside loops: restore their foreach variables
  for (std::size_t k = f.loops.size(); k-- > 0;)
    for (auto& s : f.loops[k].saved) restore_slot(*f.scope, s.first, s.second);
  t.frames.pop_back();
}

void Impl::return_from(Task& t, const std::vector<std::string>* propagate) {
  std::vector<std::pair<std::string, std::optional<std::string>>> vals;
  if (propagate)
    for (const std::string& n : *propagate) vals.emplace_back(n, var(t, n));
  while (!t.frames.empty()) {
    Frame::Kind k = t.frames.back().kind;
    if (k == Frame::Block || k == Frame::Macro) {
      t.frames.back().block_propagate.clear();
      pop_frame(t);
      continue;
    }
    if (propagate && (k == Frame::Function || k == Frame::Directory || k == Frame::Eval || k == Frame::File)) {
      Scope* S = t.frames.back().scope.get();
      for (auto& v : vals) propagate_from(*this, t, S, v.first, v.second);
    }
    pop_frame(t);
    return;
  }
}

namespace {

void assign_loop(Impl& I, Task& t, Loop& L) {
  if (L.zip) {
    for (std::size_t k = 0; k < L.zip_lists.size(); ++k) {
      std::string n = L.names.size() == 1 ? L.names[0] + "_" + std::to_string(k) : L.names[k];
      if (L.index < L.zip_lists[k].size()) I.set_var(t, n, L.zip_lists[k][L.index]);
      else I.unset_var(t, n);
    }
    return;
  }
  I.set_var(t, L.names[0], L.items[L.index]);
}

void end_loop(Impl& I, Task& t) {
  Frame& f = t.frames.back();
  Loop L = std::move(f.loops.back());
  f.loops.pop_back();
  for (auto& s : L.saved) Impl::restore_slot(*f.scope, s.first, s.second);
  f.pc = L.end + 1;
}

long long to_int(const std::string& s) {
  char* e = nullptr;
  long long v = std::strtoll(s.c_str(), &e, 10);
  if (s.empty() || *e) throw CmdError{"foreach Invalid integer: '" + s + "'"};
  return v;
}

void start_foreach(Impl& I, Task& t, const Cmd& c, int pc) {
  std::vector<ExpandedArg> ea = I.expand_args(t, c);
  std::vector<std::string> a;
  for (auto& e : ea) a.push_back(e.v);
  if (a.empty()) throw CmdError{"called with incorrect number of arguments"};
  Loop L;
  L.start = pc;
  L.end = c.match;
  std::size_t k = 1;
  // the loop variables come before IN (several only with ZIP_LISTS)
  std::size_t in = std::find(a.begin(), a.end(), "IN") - a.begin();
  bool has_in = in < a.size() && std::find(a.begin(), a.end(), "RANGE") == a.end();
  if (has_in) {
    L.names.assign(a.begin(), a.begin() + static_cast<long>(in));
    k = in + 1;
    if (k < a.size() && a[k] == "ZIP_LISTS") {
      L.zip = true;
      for (++k; k < a.size(); ++k) {
        std::optional<std::string> v = I.var(t, a[k]);
        L.zip_lists.push_back(v ? State::split_list(*v, true) : std::vector<std::string>());
      }
      if (L.names.size() != 1 && L.names.size() != L.zip_lists.size())
        throw CmdError{"Expected " + std::to_string(L.zip_lists.size()) + " list variables, but given " + std::to_string(L.names.size())};
      for (auto& z : L.zip_lists) L.count = std::max(L.count, z.size());
    } else {
      int mode = 0;  // 1 LISTS, 2 ITEMS
      for (; k < a.size(); ++k) {
        if (a[k] == "LISTS" && mode != 2) {
          mode = 1;
          continue;
        }
        if (a[k] == "ITEMS") {
          mode = 2;
          continue;
        }
        if (mode == 1) {
          std::optional<std::string> v = I.var(t, a[k]);
          if (v)
            for (std::string& e : State::split_list(*v, true)) L.items.push_back(std::move(e));
        } else if (mode == 2) {
          L.items.push_back(a[k]);
        } else {
          throw CmdError{"foreach called with incorrect arguments"};
        }
      }
      L.count = L.items.size();
    }
  } else {
    L.names.push_back(a[0]);
    if (a.size() > 1 && a[1] == "RANGE") {
      long long start = 0, stop = 0, step = 1;
      if (a.size() == 3) stop = to_int(a[2]);
      else if (a.size() == 4 || a.size() == 5) {
        start = to_int(a[2]);
        stop = to_int(a[3]);
        if (a.size() == 5) step = to_int(a[4]);
      } else {
        throw CmdError{"foreach called with incorrect number of arguments"};
      }
      if (step <= 0 || stop < start) {
        if (!(a.size() == 3 && stop >= 0)) throw CmdError{"foreach called with incorrect range specification: start " + std::to_string(start) + ", stop " + std::to_string(stop) + ", step " + std::to_string(step)};
      }
      for (long long v = start; v <= stop; v += step) L.items.push_back(std::to_string(v));
    } else {
      L.items.assign(a.begin() + 1, a.end());
    }
    L.count = L.items.size();
  }
  Frame& f = t.frames.back();
  if (L.count == 0) {
    f.pc = c.match + 1;
    return;
  }
  std::vector<std::string> vars;
  if (L.zip)
    for (std::size_t z = 0; z < L.zip_lists.size(); ++z)
      vars.push_back(L.names.size() == 1 ? L.names[0] + "_" + std::to_string(z) : L.names[z]);
  else vars = L.names;
  for (auto& n : vars) L.saved.emplace_back(n, Impl::save_slot(*f.scope, n));
  f.loops.push_back(std::move(L));
  assign_loop(I, t, f.loops.back());
  f.pc = pc + 1;
}

// Leaves the block() and macro frames above the innermost frame that has a loop, for break() and continue().
Loop* innermost_loop(Impl& I, Task& t) {
  while (t.frames.back().loops.empty() && (t.frames.back().kind == Frame::Block || t.frames.back().kind == Frame::Macro) &&
         t.frames.size() > 1) {
    std::size_t below = t.frames.size() - 2;
    if (t.frames[below].loops.empty()) break;
    I.pop_frame(t);
  }
  Frame& f = t.frames.back();
  return f.loops.empty() ? nullptr : &f.loops.back();
}

}  // namespace

bool Impl::step(Task& t) {
  if (t.frames.empty()) {
    if (!t.window.empty()) {  // the commands ran: the task ends when what it left in the window has
      t.front_done = true;
      t.st = Task::Blocked;
      advance(t);
      return false;
    }
    finish(t, t.send_error, t.send_error ? t.error : std::string());
    return false;
  }
  if (t.frames.back().pc >= t.frames.back().end) {
    if (!t.window.empty() && gate_pop(t) == Gate::Wait) {
      t.st = Task::Blocked;
      return false;
    }
    pop_frame(t);
    return true;
  }
  Frame& f = t.frames.back();
  const int pc = f.pc;
  CodeP code = f.code;  // keeps the commands alive if the frame goes away
  const Cmd& c = code->cmds[static_cast<std::size_t>(pc)];
  t.cur_code = code;
  t.cur_idx = pc;
  if (!t.window.empty() || (c.name == "execute_process" && !st->sequential)) {
    switch (gate(t, c, pc)) {
      case Gate::Run: break;
      case Gate::Done: return t.st == Task::Ready;
      case Gate::Wait: t.st = Task::Blocked; return false;
    }
  }
  const std::string& n = c.name;
  switch (n[0]) {
    case 'i':
      if (n == "if") {
        if (condition(t, expand_args(t, c))) {
          f.pc = pc + 1;
          return true;
        }
        for (int k = c.match;;) {
          const Cmd& b = code->cmds[static_cast<std::size_t>(k)];
          if (b.name == "elseif") {
            t.cur_idx = k;
            if (condition(t, expand_args(t, b))) {
              t.frames.back().pc = k + 1;
              return true;
            }
            k = b.match;
            continue;
          }
          t.frames.back().pc = k + 1;  // else, endif
          return true;
        }
      }
      if (n == "include_guard") {
        // as cmake: the rest of this file is skipped when the file (or directory, or GLOBAL) was already guarded
        std::vector<ExpandedArg> ea = expand_args(t, c);
        std::string scope = ea.empty() ? "FILE" : ea[0].v;
        std::string key;
        // the guard belongs to the file: GLOBAL across the build, DIRECTORY within the binary directory, FILE alone
        std::string file = var(t, "CMAKE_CURRENT_LIST_FILE").value_or("");
        if (scope == "GLOBAL") key = "global:" + file;
        else if (scope == "DIRECTORY") key = "dir:" + var(t, "CMAKE_CURRENT_BINARY_DIR").value_or("") + ":" + file;
        else if (scope == "FILE" || scope.empty()) key = "file:" + file;
        else throw CmdError{"include_guard called with incorrect number of arguments"};
        if (!include_guards.insert(key).second) {
          return_from(t, nullptr);
          return true;
        }
        t.frames.back().pc = pc + 1;
        return t.st == Task::Ready;
      }
      break;
    case 'e':
      if (n == "elseif" || n == "else") {
        f.pc = c.end + 1;
        return true;
      }
      if (n == "endif") {
        f.pc = pc + 1;
        return true;
      }
      if (n == "endforeach") {
        if (f.loops.empty() || f.loops.back().end != pc) throw CmdError{"endforeach without a matching foreach"};
        Loop& L = f.loops.back();
        if (++L.index < L.count) {
          assign_loop(*this, t, L);
          f.pc = L.start + 1;
        } else {
          end_loop(*this, t);
        }
        return true;
      }
      if (n == "endwhile") {
        f.pc = c.match;
        return true;
      }
      if (n == "endfunction" || n == "endmacro" || n == "endblock") {
        f.pc = pc + 1;
        return true;
      }
      break;
    case 'f':
      if (n == "foreach") {
        start_foreach(*this, t, c, pc);
        return true;
      }
      if (n == "function") {
        std::vector<ExpandedArg> ea = expand_args(t, c);
        if (ea.empty()) throw CmdError{"called with incorrect number of arguments"};
        Function fn;
        fn.name = ea[0].v;
        fn.code = code;
        fn.begin = pc + 1;
        fn.end = c.match;
        for (std::size_t k = 1; k < ea.size(); ++k) fn.params.push_back(ea[k].v);
        std::string l = lower(fn.name);
        auto old = functions.find(l);
        if (old != functions.end()) functions["_" + l] = old->second;
        else if (builtins.count(l)) builtins["_" + l] = builtins[l];
        functions[l] = std::move(fn);
        t.frames.back().pc = c.match + 1;
        return true;
      }
      break;
    case 'm':
      if (n == "macro") {
        std::vector<ExpandedArg> ea = expand_args(t, c);
        if (ea.empty()) throw CmdError{"called with incorrect number of arguments"};
        Function fn;
        fn.name = ea[0].v;
        fn.code = code;
        fn.begin = pc + 1;
        fn.end = c.match;
        fn.macro = true;
        for (std::size_t k = 1; k < ea.size(); ++k) fn.params.push_back(ea[k].v);
        std::string l = lower(fn.name);
        auto old = functions.find(l);
        if (old != functions.end()) functions["_" + l] = old->second;
        else if (builtins.count(l)) builtins["_" + l] = builtins[l];
        functions[l] = std::move(fn);
        t.frames.back().pc = c.match + 1;
        return true;
      }
      break;
    case 'w':
      if (n == "while") {
        bool cont = condition(t, expand_args(t, c));
        Frame& g = t.frames.back();
        bool mine = !g.loops.empty() && g.loops.back().start == pc && g.loops.back().is_while;
        if (cont) {
          if (!mine) {
            Loop L;
            L.is_while = true;
            L.start = pc;
            L.end = c.match;
            g.loops.push_back(std::move(L));
          }
          g.pc = pc + 1;
        } else {
          if (mine) g.loops.pop_back();
          g.pc = c.match + 1;
        }
        return true;
      }
      break;
    case 'b':
      if (n == "break") {
        Loop* L = innermost_loop(*this, t);
        if (!L) throw CmdError{"A BREAK command was found outside of a proper FOREACH or WHILE loop scope."};
        end_loop(*this, t);
        return true;
      }
      if (n == "block") {
        std::vector<ExpandedArg> ea = expand_args(t, c);
        bool vars = true;
        std::vector<std::string> prop;
        for (std::size_t k = 0; k < ea.size(); ++k) {
          if (ea[k].v == "SCOPE_FOR") {
            vars = false;
            while (k + 1 < ea.size() && (ea[k + 1].v == "VARIABLES" || ea[k + 1].v == "POLICIES"))
              if (ea[++k].v == "VARIABLES") vars = true;
          } else if (ea[k].v == "PROPAGATE") {
            for (++k; k < ea.size(); ++k) prop.push_back(ea[k].v);
          } else {
            throw CmdError{"called with unsupported argument \"" + ea[k].v + "\""};
          }
        }
        Frame& g = t.frames.back();
        g.pc = c.match + 1;
        Frame b;
        b.kind = Frame::Block;
        b.code = code;
        b.pc = pc + 1;
        b.end = c.match;
        b.scope = vars ? new_layer(g.scope, t.id, false) : g.scope;
        b.dir = g.dir;
        b.block_vars = vars;
        b.block_propagate = std::move(prop);
        b.fn_name = g.fn_name;
        t.frames.push_back(std::move(b));
        return true;
      }
      break;
    case 'c':
      if (n == "continue") {
        Loop* L = innermost_loop(*this, t);
        if (!L) throw CmdError{"A CONTINUE command was found outside of a proper FOREACH or WHILE loop scope."};
        t.frames.back().pc = L->end;
        return true;
      }
      break;
    case 'r':
      if (n == "return") {
        std::vector<ExpandedArg> ea = expand_args(t, c);
        std::vector<std::string> prop;
        bool has = false;
        for (std::size_t k = 0; k < ea.size(); ++k) {
          if (k == 0 && ea[k].v == "PROPAGATE") {
            has = true;
            continue;
          }
          if (!has) throw CmdError{"called with unsupported argument \"" + ea[k].v + "\""};
          prop.push_back(ea[k].v);
        }
        return_from(t, has ? &prop : nullptr);
        return true;
      }
      break;
  }
  // an ordinary command
  std::vector<ExpandedArg> ea = expand_args(t, c);
  std::vector<std::string> args;
  args.reserve(ea.size());
  for (auto& e : ea) args.push_back(std::move(e.v));
  t.frames.back().pc = pc + 1;
  invoke(t, c.orig, std::move(args), c.line);
  return t.st == Task::Ready;
}

void Impl::fail(Task& t, const std::string& msg) {
  t.failing = true;
  emit(MessageLevel::FatalError, &t, "", msg);
  finish(t, true, where(t) + ": " + msg);
}

void Impl::finish(Task& t, bool failed, const std::string& err) {
  t.st = failed ? Task::Failed : Task::Done;
  if (failed && !err.empty()) t.error = err;
  // frames that end abnormally do not restore: the task's layers go with it
  t.frames.clear();
  while (!t.window.empty()) {  // only when the task is stopped from outside (forget, a failed parent)
    discard(t, *t.window.back());
    t.window.pop_back();
  }
  if (t.parent) child_ended(t);
}

// A command the task ran in program order failed. Entries before it may still be running: CMake would have finished them
// first, and one of them may fail before it, so the error waits in the window for them (an Error entry).
void Impl::front_fail(Task& t, const std::string& msg) {
  if (t.window.empty()) {
    fail(t, msg);
    return;
  }
  auto e = std::make_unique<Entry>();
  e->seq = t.next_seq++;
  e->task = t.id;
  e->kind = Entry::Error;
  e->st = Entry::Ran;
  e->fx.reads.push_back(Res{Res::Ctl, std::string()});
  e->fx.writes.push_back(Res{Res::Ctl, std::string()});
  e->fx.writes.push_back(Res{Res::Out, std::string()});
  e->code = t.cur_code;
  e->idx = t.cur_idx;
  e->at = where(t);
  e->stack = stack_lines(t);
  e->error = msg;
  e->failed = true;
  for (auto& o : t.window) e->preds.push_back(o->seq);  // every earlier entry may still print or fail
  t.window.push_back(std::move(e));
  t.frames.clear();
  t.front_done = true;
  t.st = Task::Blocked;
  advance(t);
}

void Impl::run_task(Task& t) {
  Task* saved = current;
  current = &t;
  for (int n = 0; n < slice && t.st == Task::Ready; ++n) {
    bool go;
    try {
      go = step(t);
    } catch (const CmdError& e) {
      front_fail(t, e.msg);
      go = false;
    }
    if (!go) break;
  }
  current = saved;
}

bool Impl::run_all(bool block) {
  for (;;) {
    while (!ready.empty()) {
      TaskId id = ready.front();
      ready.pop_front();
      auto it = tasks.find(id);
      if (it == tasks.end() || it->second->st != Task::Ready) continue;
      Task& t = *it->second;
      run_task(t);
      if (t.st == Task::Ready && std::find(ready.begin(), ready.end(), id) == ready.end()) ready.push_back(id);
      reap_tasks();
    }
    if (procs.empty()) break;
    if (!poll_processes(block ? 50 : 0) && !block) break;
  }
  for (auto& t : tasks)
    if (t.second->st != Task::Done && t.second->st != Task::Failed) return true;
  return false;
}

void Impl::reap_tasks() {
  std::vector<TaskId> r = std::move(reap);
  reap.clear();
  for (TaskId id : r) {
    auto it = tasks.find(id);
    if (it != tasks.end() && it->second.get() != current && (it->second->st == Task::Done || it->second->st == Task::Failed))
      tasks.erase(it);
  }
}

// ---- paths, directories, targets ----------------------------------------------------------------------------------
std::string Impl::source_path(const std::string& base, const std::string& p) const {
  std::string r = abs_path(base, p);
  if (r.size() > 1 && r[0] == '/' && r.find("/.") != std::string::npos) r = abs_path("/", r.substr(1));
  return r;
}

std::string Impl::abs_path(const std::string& base, const std::string& p) const {
  if (!p.empty() && (p[0] == '/' || (p.size() > 2 && p[1] == ':'))) return p;
  std::string r = base;
  if (!p.empty()) r += (r.empty() || r.back() == '/' ? "" : "/") + p;
  // collapse "." and ".." components
  std::vector<std::string> parts;
  std::string cur;
  bool absolute = !r.empty() && r[0] == '/';
  std::stringstream ss(r);
  while (std::getline(ss, cur, '/')) {
    if (cur.empty() || cur == ".") continue;
    if (cur == ".." && !parts.empty() && parts.back() != "..") parts.pop_back();
    else parts.push_back(cur);
  }
  std::string out = absolute ? "/" : "";
  for (std::size_t k = 0; k < parts.size(); ++k) out += (k ? "/" : "") + parts[k];
  return out.empty() ? "/" : out;
}

Dir* Impl::find_dir(Dir* from, const std::string& path) {
  std::string a = abs_path(from ? from->source : top_dir->source, path);
  for (auto& d : dirs)
    if (d->source == a || d->binary == a) return d.get();
  return nullptr;
}

Target* Impl::find_target(const std::string& name) {
  auto it = targets.find(name);
  if (it == targets.end()) return nullptr;
  return it->second.get();
}

// ---- State ------------------------------------------------------------------------------------------------------------
TaskId Call::task() const { return t_->id; }
std::optional<std::string> Call::get(std::string_view var) const { return st_->impl()->var(*t_, std::string(var)); }
void Call::set(const std::string& var, const std::string& value) const { st_->impl()->set_var(*t_, var, value); }
void Call::unset(const std::string& var) const { st_->impl()->unset_var(*t_, var); }
void Call::set_parent(const std::string& var, const std::string& value) const { st_->impl()->set_parent(*t_, var, value); }
std::string Call::file() const { return t_->cur_code ? t_->cur_code->file : std::string(); }
int Call::line() const {
  return t_->cur_code && t_->cur_idx >= 0 ? t_->cur_code->cmds[static_cast<std::size_t>(t_->cur_idx)].line : 0;
}

namespace {
std::string cwd() {
#if defined(__unix__) || defined(__APPLE__)
  char buf[4096];
  if (getcwd(buf, sizeof buf)) return buf;
#endif
  return "/";
}
}  // namespace

// CMAKE_ROOT: where CMake's own modules live (Modules/ under it), as cmake sets it. NFCAST_CMAKE_ROOT overrides; otherwise
// the newest /usr/share/cmake-X.Y or /usr/local/share/cmake-X.Y that has Modules/. Empty when none is installed.
std::string cmake_root() {
  if (const char* e = std::getenv("NFCAST_CMAKE_ROOT"); e && *e) return e;
  std::string best;
  for (const char* base : {"/usr/share", "/usr/local/share"}) {
    DIR* d = opendir(base);
    if (!d) continue;
    while (dirent* ent = readdir(d)) {
      std::string n = ent->d_name;
      if (n.compare(0, 6, "cmake-") != 0) continue;
      std::string root = std::string(base) + "/" + n;
      struct stat st{};
      if (stat((root + "/Modules").c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) continue;
      if (best.empty() || n > best.substr(best.rfind('/') + 1)) best = root;
    }
    closedir(d);
    if (!best.empty()) break;
  }
  return best;
}

State::State(std::string source_dir, std::string binary_dir) : impl_(new Impl) {
  Impl& I = *impl_;
  I.st = this;
  I.top = std::make_shared<Scope>();
  std::string c = cwd();
  if (source_dir.empty()) source_dir = c;
  if (binary_dir.empty()) binary_dir = source_dir;
  auto d = std::make_unique<Dir>();
  d->source = I.abs_path(c, source_dir);
  d->binary = I.abs_path(c, binary_dir);
  d->scope = I.top;
  I.top_dir = d.get();
  I.dirs.push_back(std::move(d));
  register_builtins(I);
  auto put = [&](const char* n, const std::string& v) { I.top->vars[n] = Slot{Slot::Value, v, nullptr}; };
  put("CMAKE_SOURCE_DIR", I.top_dir->source);
  put("CMAKE_BINARY_DIR", I.top_dir->binary);
  put("CMAKE_CURRENT_SOURCE_DIR", I.top_dir->source);
  put("CMAKE_CURRENT_BINARY_DIR", I.top_dir->binary);
  put("CMAKE_CURRENT_LIST_DIR", I.top_dir->source);
  put("CMAKE_CURRENT_LIST_FILE", I.top_dir->source + "/CMakeLists.txt");
  put("PROJECT_SOURCE_DIR", I.top_dir->source);
  put("PROJECT_BINARY_DIR", I.top_dir->binary);
  put("CMAKE_VERSION", "3.28.0");
  put("CMAKE_MAJOR_VERSION", "3");
  put("CMAKE_MINOR_VERSION", "28");
  put("CMAKE_PATCH_VERSION", "0");
  put("CMAKE_COMMAND", "cmake");
  put("CMAKE_FILES_DIRECTORY", "/CMakeFiles");
  if (std::string root = cmake_root(); !root.empty()) put("CMAKE_ROOT", root);
  put("CMAKE_ROLE", "PROJECT");
  put("NFCAST_CMAKE", "1");
  put("CMAKE_GENERATOR", "Ninja");
#if defined(__APPLE__)
  put("APPLE", "1");
  put("UNIX", "1");
  put("CMAKE_HOST_SYSTEM_NAME", "Darwin");
  put("CMAKE_HOST_APPLE", "1");
  put("CMAKE_HOST_UNIX", "1");
#elif defined(_WIN32)
  put("WIN32", "1");
  put("CMAKE_HOST_SYSTEM_NAME", "Windows");
  put("CMAKE_HOST_WIN32", "1");
#else
  put("UNIX", "1");
  put("CMAKE_HOST_UNIX", "1");
  put("CMAKE_HOST_SYSTEM_NAME", "Linux");
#endif
  // The compiler and system variables that project() sets once a language is enabled, from the host the engine was built
  // for (no compiler is run): the same values as CMake on this host with the same compiler (the CMAKE_CXX_* ones are
  // what CMake reports for c++, not a path). They are what the usual checks and macro configurations branch on.
  // The compilers the generator uses: CXX and CC from the environment, else c++ and cc.
  // (CMAKE_C_COMPILER and CMAKE_CXX_COMPILER are set when a language is enabled: enable_library_arch)
#if defined(__clang__)
  put("CMAKE_CXX_COMPILER_ID", "Clang");
  put("CMAKE_C_COMPILER_ID", "Clang");
  put("CMAKE_C_COMPILE_FEATURES", "c_std_90;c_std_99;c_std_11;c_std_17");
  put("CMAKE_CXX_COMPILE_FEATURES", "cxx_std_98;cxx_std_11;cxx_std_14;cxx_std_17;cxx_std_20");
  put("CMAKE_CXX_STANDARD_DEFAULT", __clang_major__ >= 16 ? "17" : "14");
  put("CMAKE_C_STANDARD_DEFAULT", "17");
  put("CMAKE_CXX_COMPILER_VERSION", std::to_string(__clang_major__) + "." + std::to_string(__clang_minor__) + "." +
                                        std::to_string(__clang_patchlevel__));
#elif defined(__GNUC__)
  put("CMAKE_CXX_COMPILER_ID", "GNU");
  put("CMAKE_C_COMPILER_ID", "GNU");
  put("CMAKE_COMPILER_IS_GNUCC", "1");
  put("CMAKE_COMPILER_IS_GNUCXX", "1");
#if !defined(__APPLE__)
  for (const std::string lang : {"C", "CXX"}) {  // what CheckPIESupported tries
    put(("_CMAKE_" + lang + "_PIE_MAY_BE_SUPPORTED_BY_LINKER").c_str(), "1");
    put(("CMAKE_" + lang + "_COMPILE_OPTIONS_PIE").c_str(), "-fPIE");
    put(("CMAKE_" + lang + "_LINK_OPTIONS_PIE").c_str(), "-fPIE;-pie");
    put(("CMAKE_" + lang + "_LINK_OPTIONS_NO_PIE").c_str(), "-no-pie");
  }
#endif
  // what the compiler offers (CMake 3.28's list for gcc 13; find modules and projects pick by it)
  put("CMAKE_C_COMPILE_FEATURES", "c_std_90;c_function_prototypes;c_std_99;c_restrict;c_variadic_macros;c_std_11;c_static_assert;c_std_17;c_std_23");
  put("CMAKE_CXX_COMPILE_FEATURES",
      "cxx_std_98;cxx_template_template_parameters;"
      "cxx_std_11;cxx_alias_templates;cxx_alignas;cxx_alignof;cxx_attributes;cxx_auto_type;cxx_constexpr;cxx_decltype;cxx_decltype_incomplete_return_types;cxx_default_function_template_args;cxx_defaulted_functions;cxx_defaulted_move_initializers;cxx_delegating_constructors;cxx_deleted_functions;cxx_enum_forward_declarations;cxx_explicit_conversions;cxx_extended_friend_declarations;cxx_extern_templates;cxx_final;cxx_func_identifier;cxx_generalized_initializers;cxx_inheriting_constructors;cxx_inline_namespaces;cxx_lambdas;cxx_local_type_template_args;cxx_long_long_type;cxx_noexcept;cxx_nonstatic_member_init;cxx_nullptr;cxx_override;cxx_range_for;cxx_raw_string_literals;cxx_reference_qualified_functions;cxx_right_angle_brackets;cxx_rvalue_references;cxx_sizeof_member;cxx_static_assert;cxx_strong_enums;cxx_thread_local;cxx_trailing_return_types;cxx_unicode_literals;cxx_uniform_initialization;cxx_unrestricted_unions;cxx_user_literals;cxx_variadic_macros;cxx_variadic_templates;"
      "cxx_std_14;cxx_aggregate_default_initializers;cxx_attribute_deprecated;cxx_binary_literals;cxx_contextual_conversions;cxx_decltype_auto;cxx_digit_separators;cxx_generic_lambdas;cxx_lambda_init_captures;cxx_relaxed_constexpr;cxx_return_type_deduction;cxx_variable_templates;"
      "cxx_std_17;"
      "cxx_std_20;"
      "cxx_std_23");
  put("CMAKE_CXX_STANDARD_DEFAULT", __GNUC__ >= 16 ? "20" : __GNUC__ >= 11 ? "17" : "14");
  put("CMAKE_C_STANDARD_DEFAULT", __GNUC__ >= 15 ? "23" : "17");
  put("CMAKE_CXX_COMPILER_VERSION", std::to_string(__GNUC__) + "." + std::to_string(__GNUC_MINOR__) + "." +
                                        std::to_string(__GNUC_PATCHLEVEL__));
#elif defined(_MSC_VER)
  put("CMAKE_CXX_COMPILER_ID", "MSVC");
  put("CMAKE_C_COMPILER_ID", "MSVC");
  put("CMAKE_CXX_COMPILER_VERSION", std::to_string(_MSC_VER / 100) + "." + std::to_string(_MSC_VER % 100));
#endif
#if defined(__APPLE__)
  put("CMAKE_SYSTEM_NAME", "Darwin");
#elif defined(_WIN32)
  put("CMAKE_SYSTEM_NAME", "Windows");
#else
  put("CMAKE_SYSTEM_NAME", "Linux");
#endif
#if !defined(_WIN32)
  // the install prefix is a cache variable with CMake's default (a -D value given before this wins)
  if (!I.cache.count("CMAKE_INSTALL_PREFIX"))
    I.cache["CMAKE_INSTALL_PREFIX"] = CacheEntry{"/usr/local", "PATH", "Install path prefix prepended onto install directories.", {}};
#endif
  // the compiler launchers start as the environment says, as in CMake (CMAKE_<LANG>_COMPILER_LAUNCHER)
  for (const char* lang : {"C", "CXX"}) {
    const std::string name = std::string("CMAKE_") + lang + "_COMPILER_LAUNCHER";
    const char* env = std::getenv(name.c_str());
    if (env && *env && !I.cache.count(name)) I.cache[name] = CacheEntry{env, "STRING", "Compiler launcher.", {}};
  }
#if defined(__x86_64__) || defined(_M_X64)
  put("CMAKE_SYSTEM_PROCESSOR", "x86_64");
#elif defined(__aarch64__) || defined(_M_ARM64)
  put("CMAKE_SYSTEM_PROCESSOR", "aarch64");
#elif defined(__i386__) || defined(_M_IX86)
  put("CMAKE_SYSTEM_PROCESSOR", "i686");
#endif
}

State::~State() {
  impl_->procs.clear();
  delete impl_;  // the entries' processes are killed and reaped with them
}

void State::def_command(const std::string& name, Command c) { impl_->host_cmds[lower(name)] = std::move(c); }
bool State::has_command(const std::string& name) const {
  std::string l = lower(name);
  return impl_->functions.count(l) || impl_->host_cmds.count(l) || impl_->builtins.count(l);
}
std::optional<std::string> State::get(const std::string& var) const { return impl_->get(*impl_->top, var); }
void State::set(const std::string& var, const std::string& value) { impl_->write(0, *impl_->top, var, value); }
void State::unset(const std::string& var) { impl_->write(0, *impl_->top, var, std::nullopt); }
void State::def_live(const std::string& var, std::function<std::string()> get, std::function<void(const std::string&)> set) {
  Slot& s = impl_->top->vars[var];
  s.kind = Slot::Live;
  s.v.clear();
  s.live = std::make_shared<LiveVar>(LiveVar{std::move(get), std::move(set)});
}
std::optional<std::string> State::get_cache(const std::string& var) const {
  auto it = impl_->cache.find(var);
  if (it == impl_->cache.end()) return std::nullopt;
  return it->second.value;
}
void State::set_cache(const std::string& var, const std::string& value, const std::string& type, const std::string& doc) {
  CacheEntry& e = impl_->cache[var];
  e.value = value;
  e.type = type;
  e.doc = doc;
}
std::string State::expand(std::string_view text) {
  return impl_->expand_text(nullptr, *impl_->top, std::string(text), true, 0);
}

std::vector<std::string> State::targets() const {
  std::vector<std::string> out;
  for (Target* t : impl_->target_order) out.push_back(t->name);
  return out;
}

void State::set_slice(int commands) { impl_->slice = commands < 1 ? 1 : commands; }

namespace {
Result result_of(const Task& t) {
  Result r;
  r.task = t.id;
  if (t.st == Task::Done) r.status = Result::Done;
  else if (t.st == Task::Failed) r.status = Result::Failed;
  else r.status = Result::Waiting;
  r.error = t.error;
  r.propagated = t.outbox;
  return r;
}

CodeP call_code(const std::string& file, int line, const std::string& command, const std::vector<std::string>& args) {
  auto code = std::make_shared<Code>();
  code->file = file;
  Cmd c;
  c.orig = command;
  c.name = lower(command);
  c.line = line;
  for (const std::string& a : args) c.args.push_back(Arg{Arg::Bracket, a});
  code->cmds.push_back(std::move(c));
  return code;
}
}  // namespace

TaskId State::spawn(std::string_view code, const std::string& file) {
  Impl& I = *impl_;
  Task* t = I.new_task(file);
  auto c = std::make_shared<Code>();
  std::string err;
  if (!parse(std::string(code), file, *c, err)) {
    t->st = Task::Failed;
    t->error = err;
    return t->id;
  }
  t->bottom = I.new_layer(I.top, t->id, true);
  I.push_code(*t, c, Frame::Eval, t->bottom, I.top_dir);
  I.ready.push_back(t->id);
  return t->id;
}

TaskId State::spawn_call(const std::string& command, const std::vector<std::string>& args) {
  Impl& I = *impl_;
  Task* t = I.new_task(command);
  t->bottom = I.new_layer(I.top, t->id, true);
  I.push_code(*t, call_code("<host>", 0, command, args), Frame::Eval, t->bottom, I.top_dir);
  I.ready.push_back(t->id);
  return t->id;
}

Result State::exec(std::string_view code, const std::string& file) {
  Impl& I = *impl_;
  auto c = std::make_shared<Code>();
  std::string err;
  if (!parse(std::string(code), file, *c, err)) {
    Result r;
    r.status = Result::Failed;
    r.error = err;
    return r;
  }
  Task* t = I.new_task(file);
  I.push_code(*t, c, Frame::Eval, I.top, I.top_dir);
  I.ready.push_back(t->id);
  Result r = wait(t->id);
  if (r.status != Result::Waiting) forget(r.task);
  return r;
}

Result State::call(const std::string& command, const std::vector<std::string>& args) {
  TaskId id = spawn_call(command, args);
  Result r = wait(id);
  if (r.status != Result::Waiting) forget(id);
  return r;
}

bool State::run(bool block) { return impl_->run_all(block); }

Result State::wait(TaskId id) {
  Impl& I = *impl_;
  for (;;) {
    auto it = I.tasks.find(id);
    if (it == I.tasks.end()) {
      Result r;
      r.status = Result::Failed;
      r.error = "no task " + std::to_string(id);
      return r;
    }
    Task& t = *it->second;
    if (t.st == Task::Done || t.st == Task::Failed) return result_of(t);
    // run until this task ends or nothing moves
    bool moved = false;
    while (!I.ready.empty() && t.st != Task::Done && t.st != Task::Failed) {
      TaskId r = I.ready.front();
      I.ready.pop_front();
      auto ri = I.tasks.find(r);
      if (ri == I.tasks.end() || ri->second->st != Task::Ready) continue;
      Task& rt = *ri->second;
      if (&rt == I.current) continue;  // the task whose command called into the State
      I.run_task(rt);
      moved = true;
      if (rt.st == Task::Ready && std::find(I.ready.begin(), I.ready.end(), r) == I.ready.end()) I.ready.push_back(r);
      I.reap_tasks();
    }
    if (t.st == Task::Done || t.st == Task::Failed) return result_of(t);
    if (!I.procs.empty()) {
      I.poll_processes(50);
      continue;
    }
    if (!moved) return result_of(t);
  }
}

Result State::result(TaskId id) const {
  auto it = impl_->tasks.find(id);
  if (it == impl_->tasks.end()) {
    Result r;
    r.status = Result::Failed;
    r.error = "no task " + std::to_string(id);
    return r;
  }
  return result_of(*it->second);
}

bool State::finished(TaskId id) const {
  auto it = impl_->tasks.find(id);
  return it == impl_->tasks.end() || it->second->st == Task::Done || it->second->st == Task::Failed;
}

void State::forget(TaskId id) {
  auto it = impl_->tasks.find(id);
  if (it == impl_->tasks.end()) return;
  if (it->second->st != Task::Done && it->second->st != Task::Failed) impl_->finish(*it->second, true, "forgotten");
  impl_->tasks.erase(it);
}

std::vector<TaskId> State::tasks() const {
  std::vector<TaskId> out;
  for (auto& t : impl_->tasks)
    if (!t.second->parent && t.second->st != Task::Done && t.second->st != Task::Failed) out.push_back(t.first);
  return out;
}

void State::resume(TaskId id) {
  auto it = impl_->tasks.find(id);
  if (it == impl_->tasks.end() || it->second->st != Task::WaitHost) return;
  it->second->st = Task::Ready;
  impl_->ready.push_back(id);
}

void State::fail(TaskId id, const std::string& message) {
  auto it = impl_->tasks.find(id);
  if (it == impl_->tasks.end() || it->second->st != Task::WaitHost) return;
  impl_->fail(*it->second, message);
}

void State::task_set(TaskId id, const std::string& var, const std::string& value) {
  auto it = impl_->tasks.find(id);
  if (it == impl_->tasks.end() || it->second->frames.empty()) return;
  impl_->set_var(*it->second, var, value);
}

std::vector<std::string> State::split_list(std::string_view list, bool keep_empty) {
  std::vector<std::string> out;
  if (list.empty()) return out;
  // Most lists hold no escaped ';' and no bracket, so each item is a plain slice of list.
  if (list.find_first_of("\\[") == std::string_view::npos) {
    for (std::size_t start = 0;;) {
      std::size_t semi = list.find(';', start);
      std::size_t end = semi == std::string_view::npos ? list.size() : semi;
      if (end > start || keep_empty) out.emplace_back(list.substr(start, end - start));
      if (semi == std::string_view::npos) break;
      start = semi + 1;
    }
    return out;
  }
  std::string cur;
  int depth = 0;
  for (std::size_t k = 0; k < list.size(); ++k) {
    char c = list[k];
    if (c == '\\' && k + 1 < list.size() && list[k + 1] == ';') {
      cur += ';';
      ++k;
      continue;
    }
    if (c == '[') ++depth;
    else if (c == ']' && depth > 0) --depth;
    else if (c == ';' && depth == 0) {
      if (!cur.empty() || keep_empty) out.push_back(cur);
      cur.clear();
      continue;
    }
    cur += c;
  }
  if (!cur.empty() || (keep_empty && !list.empty())) out.push_back(cur);
  return out;
}

std::string State::join_list(const std::vector<std::string>& items) {
  std::string out;
  for (std::size_t k = 0; k < items.size(); ++k) {
    if (k) out += ';';
    for (char c : items[k]) {
      if (c == ';') out += '\\';
      out += c;
    }
  }
  return out;
}

bool State::is_true(std::string_view value) { return constant(std::string(value)) == 1; }

}  // namespace cmake
}  // namespace nfcast
