/* misc-include-cleaner.  A name the main file spells refers to the declarations
   of that name at namespace scope, or to the macro of that name, that the host
   preprocessor's output shows in other files.  For the standard library the
   header to include comes from a table instead.  Members are not references.
   Where it cannot tell, it says nothing: an include is kept if any spelled name
   could come from it. */
#include "include_cleaner.h"
#include "include_block.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <regex>
#include <set>
#include <unordered_map>
#include <unordered_set>

#include "include_cleaner_std.inc"

namespace edgtidy {
namespace {

using Names = std::unordered_set<std::string>;
using FileSet = std::set<int>;

struct Token {
  std::string text;
  size_t offset = 0; /* in the main file */
  uint32_t line = 0, col = 0;
  int file = 0;
  bool id = false;
  bool directive = false;
};

bool word_start(char c) { return std::isalpha(static_cast<unsigned char>(c)) || c == '_' || c == '$' || (c & 0x80); }
bool word_char(char c) { return word_start(c) || std::isdigit(static_cast<unsigned char>(c)); }

/* Splits `s` into identifiers and punctuation; literals and comments are left
   out, and so is the rest of an #include line. */
void lex(const std::string &s, int file, std::vector<Token> &out) {
  uint32_t line = 1;
  size_t line_start = 0, i = 0;
  bool directive = false, at_line_start = true;
  auto newline = [&](size_t at) {
    ++line;
    line_start = at + 1;
  };
  auto push = [&](size_t from, size_t len, bool id) {
    out.push_back({s.substr(from, len), from, line, static_cast<uint32_t>(from - line_start + 1), file, id, directive});
  };
  while (i < s.size()) {
    const char c = s[i];
    if (c == '\n') {
      newline(i++);
      directive = false;
      at_line_start = true;
    } else if (c == '\\' && i + 1 < s.size() && (s[i + 1] == '\n' || s[i + 1] == '\r')) {
      i += s[i + 1] == '\r' ? 2 : 1;
      if (i < s.size() && s[i] == '\n') newline(i++);
    } else if (std::isspace(static_cast<unsigned char>(c))) {
      ++i;
    } else if (c == '/' && i + 1 < s.size() && s[i + 1] == '/') {
      while (i < s.size() && s[i] != '\n') ++i;
    } else if (c == '/' && i + 1 < s.size() && s[i + 1] == '*') {
      for (i += 2; i < s.size() && !(s[i] == '*' && i + 1 < s.size() && s[i + 1] == '/'); ++i) {
        if (s[i] == '\n') newline(i);
      }
      i += 2;
    } else if (c == '"' || c == '\'') {
      for (++i; i < s.size() && s[i] != c && s[i] != '\n'; ++i) {
        if (s[i] == '\\') ++i;
      }
      if (i < s.size() && s[i] == c) ++i;
      while (i < s.size() && word_char(s[i])) ++i; /* a literal suffix */
      push(i - 1, 0, false);
      out.back().text = "\"";
      at_line_start = false;
    } else if (std::isdigit(static_cast<unsigned char>(c))) {
      const size_t from = i;
      while (i < s.size() && (word_char(s[i]) || s[i] == '.' || s[i] == '\'' ||
                              ((s[i] == '+' || s[i] == '-') && std::strchr("eEpP", s[i - 1])))) {
        ++i;
      }
      push(from, i - from, false);
      at_line_start = false;
    } else if (word_start(c)) {
      const size_t from = i;
      while (i < s.size() && word_char(s[i])) ++i;
      if (i < s.size() && s[i] == '"' && s[i - 1] == 'R' && i - from <= 3) {
        const size_t open = s.find('(', i);
        if (open == std::string::npos) break;
        const std::string close = ")" + s.substr(i + 1, open - i - 1) + "\"";
        size_t end = s.find(close, open);
        end = end == std::string::npos ? s.size() : end + close.size();
        for (; i < end; ++i) {
          if (s[i] == '\n') newline(i);
        }
        push(i - 1, 0, false);
        out.back().text = "\"";
      } else {
        push(from, i - from, true);
        if (directive && !out.empty() && out.size() >= 2 && out[out.size() - 2].text == "#" &&
            out.back().text.compare(0, 7, "include") == 0) {
          while (i < s.size() && s[i] != '\n') ++i;
        }
      }
      at_line_start = false;
    } else {
      if (c == '#' && at_line_start) directive = true;
      static const char *const kPairs[] = {"::", "->"};
      size_t len = 1;
      for (const char *p : kPairs) {
        if (s.compare(i, 2, p) == 0) len = 2;
      }
      if (s.compare(i, 3, "...") == 0) len = 3;
      push(i, len, false);
      i += len;
      at_line_start = false;
    }
  }
}

const Names &keywords() {
  static const Names k = [] {
    Names n;
    const char *p =
        "alignas alignof asm auto bool break case catch char char8_t char16_t char32_t class concept const consteval "
        "constexpr constinit const_cast continue co_await co_return co_yield decltype default delete do double "
        "dynamic_cast else enum explicit export extern false float for friend goto if inline int long mutable "
        "namespace new noexcept nullptr operator private protected public register reinterpret_cast requires return "
        "short signed sizeof static static_assert static_cast struct switch template this thread_local throw true "
        "try typedef typeid typename union unsigned using virtual void volatile wchar_t while final override "
        "__attribute__ __extension__ __inline __inline__ __restrict __asm__ __volatile__ __const __signed__ "
        "__thread __typeof__ __decltype _Noreturn __declspec __cdecl __int128 __float128 _Float128 _Float32 "
        "_Float64 _Float16 _Float32x _Float64x restrict _Bool _Complex __complex__";
    for (const char *q = p; *q;) {
      const char *e = std::strchr(q, ' ');
      n.insert(e ? std::string(q, e) : std::string(q));
      q = e ? e + 1 : q + std::strlen(q);
    }
    return n;
  }();
  return k;
}
bool plain_name(const Token &t) { return t.id && !keywords().count(t.text); }

/* The declarations at namespace scope in preprocessed tokens. */
struct Declarations {
  std::unordered_map<std::string, FileSet> symbols; /* qualified name */
  std::unordered_map<std::string, std::set<std::string>> by_last; /* last part -> qualified */
  std::set<int> specialising; /* files that specialise a template or declare operators */
  std::unordered_map<std::string, Names> bases; /* class name -> the names of its bases */
  Names constructed;                            /* the classes that declare a constructor */
  std::vector<std::pair<std::string, int>> directives; /* global `using namespace`, and its file */

  void add(const std::vector<std::string> &scope, const std::string &name, int file) {
    std::string q;
    for (const std::string &s : scope) {
      if (!s.empty()) q += s + "::";
    }
    q += name;
    symbols[q].insert(file);
    by_last[name].insert(q);
  }
};

class Parser {
 public:
  Parser(const std::vector<Token> &t, Declarations &d) : t_(t), d_(d) {}

  void run() {
    std::vector<size_t> depth; /* names each open namespace or linkage block added */
    size_t i = 0;
    while (i < t_.size()) {
      const std::string &s = t_[i].text;
      if (s == "}") {
        if (!depth.empty()) {
          scope_.resize(scope_.size() - depth.back());
          depth.pop_back();
        }
        ++i;
      } else if (s == ";") {
        ++i;
      } else if (s == "namespace" || (s == "inline" && at(i + 1) == "namespace")) {
        const bool is_inline = s == "inline";
        i += is_inline ? 2 : 1;
        std::vector<std::string> names;
        size_t j = i;
        for (; j < t_.size() && at(j) != "{" && at(j) != "=" && at(j) != ";"; ++j) {
          if (at(j) == "inline") continue;
          if (plain_name(t_[j])) {
            /* Reserved names are the library's inline versioning namespaces. */
            const std::string &n = t_[j].text;
            names.push_back(is_inline || n.compare(0, 2, "__") == 0 ? "" : n);
          }
        }
        if (at(j) == "{") {
          depth.push_back(names.size());
          scope_.insert(scope_.end(), names.begin(), names.end());
          i = j + 1;
        } else {
          if (at(j) == "=" && !names.empty()) add(names[0], i);
          i = skip_statement(j);
        }
      } else if (s == "extern" && at(i + 1) == "\"") {
        if (at(i + 2) == "{") {
          depth.push_back(0);
          i += 3;
        } else {
          i += 2;
        }
      } else if (s == "template") {
        if (at(i + 1) == "<") {
          if (at(i + 2) == ">") d_.specialising.insert(t_[i].file);
          i = skip_angles(i + 1);
        } else {
          i = skip_statement(i);
        }
      } else {
        if (s == "using" && at(i + 1) == "namespace" && scope_.empty()) {
          std::string name;
          for (size_t j = i + 2; j < t_.size() && at(j) != ";"; ++j) {
            if (plain_name(t_[j])) name += (name.empty() ? "" : "::") + at(j);
          }
          d_.directives.emplace_back(name, t_[i].file);
        }
        i = declaration(i);
      }
    }
  }

 private:
  const std::vector<Token> &t_;
  Declarations &d_;
  std::vector<std::string> scope_;

  const std::string &at(size_t i) const {
    static const std::string none;
    return i < t_.size() ? t_[i].text : none;
  }
  void add(const std::string &name, size_t i) { d_.add(scope_, name, t_[i].file); }

  /* Past the bracket matching the one at `i`. */
  size_t skip_group(size_t i) const {
    int depth = 0;
    for (; i < t_.size(); ++i) {
      const std::string &s = t_[i].text;
      if (s == "(" || s == "{" || s == "[") ++depth;
      else if ((s == ")" || s == "}" || s == "]") && --depth == 0) return i + 1;
    }
    return i;
  }
  size_t skip_angles(size_t i) const {
    int depth = 0;
    while (i < t_.size()) {
      const std::string &s = t_[i].text;
      if (s == "(" || s == "{" || s == "[") {
        i = skip_group(i);
        continue;
      }
      if (s == "<") ++depth;
      else if (s == ">" && --depth == 0) return i + 1;
      else if (s == ";") return i;
      ++i;
    }
    return i;
  }
  size_t skip_statement(size_t i) const {
    while (i < t_.size() && at(i) != ";" && at(i) != "}") {
      i = at(i) == "(" || at(i) == "{" || at(i) == "[" ? skip_group(i) : i + 1;
    }
    return at(i) == ";" ? i + 1 : i;
  }

  size_t declaration(size_t i) {
    bool is_typedef = false;
    while (i < t_.size()) {
      const std::string &s = at(i);
      if (s == "typedef") is_typedef = true;
      else if (s != "static" && s != "extern" && s != "inline" && s != "constexpr" && s != "const" &&
               s != "volatile" && s != "friend" && s != "__extension__" && s != "thread_local") {
        break;
      }
      ++i;
    }
    const std::string &key = at(i);
    if (key == "class" || key == "struct" || key == "union" || key == "enum") {
      size_t j = i + 1;
      bool scoped = false;
      if (key == "enum" && (at(j) == "class" || at(j) == "struct")) {
        scoped = true;
        ++j;
      }
      size_t name = 0;
      if (j < t_.size() && plain_name(t_[j])) name = j++;
      if (at(j) == "<") {
        d_.specialising.insert(t_[i].file);
        name = 0;
        j = skip_angles(j);
      }
      if (at(j) == "final") ++j;
      if (at(j) == ":") {
        while (j < t_.size() && at(j) != "{" && at(j) != ";") {
          if (at(j) == "<") {
            j = skip_angles(j);
            continue;
          }
          if (name && plain_name(t_[j]) && at(j + 1) != "::") d_.bases[at(name)].insert(at(j));
          j = at(j) == "(" ? skip_group(j) : j + 1;
        }
      }
      if (at(j) == "{") {
        if (name) {
          add(at(name), name);
          const size_t end = skip_group(j);
          for (size_t k = j + 1; k + 1 < end; ++k) {
            if (at(k) == "{") k = skip_group(k) - 1;
            else if (at(k) == at(name) && at(k + 1) == "(" && at(k - 1) != "~") d_.constructed.insert(at(name));
          }
        }
        if (key == "enum" && !scoped) {
          const size_t end = skip_group(j);
          bool expect = true;
          for (size_t k = j + 1; k + 1 < end; ++k) {
            if (expect && plain_name(t_[k])) add(at(k), k);
            expect = false;
            if (at(k) == "(") k = skip_group(k) - 1;
            else if (at(k) == ",") expect = true;
          }
        }
        return declarators(skip_group(j), is_typedef);
      }
      if (at(j) == ";") {
        if (name && !is_typedef) add(at(name), name);
        return j + 1;
      }
      return declarators(j, is_typedef);
    }
    if (key == "using") {
      size_t j = i + 1;
      if (at(j) == "namespace" || at(j) == "enum") return skip_statement(j);
      if (at(j + 1) == "=") {
        add(at(j), j);
      } else {
        size_t last = 0;
        for (; j < t_.size() && at(j) != ";"; ++j) {
          if (at(j) == "<") {
            j = skip_angles(j) - 1;
          } else if (plain_name(t_[j]) && (at(j + 1) == ";" || at(j + 1) == ",")) {
            last = j;
            add(at(last), last);
          }
        }
      }
      return skip_statement(j);
    }
    return declarators(i, is_typedef);
  }

  /* The names a declaration introduces, from `i` to its `;` or body. */
  size_t declarators(size_t i, bool is_typedef) {
    bool initialiser = false, function = false;
    while (i < t_.size()) {
      const std::string &s = at(i);
      if (s == ";") return i + 1;
      if (s == "}") return i;
      if (s == "operator") {
        d_.specialising.insert(t_[i].file);
        while (i < t_.size() && at(i) != "(" && at(i) != ";") ++i;
        if (at(i) == "(" && at(i + 1) == ")") i += 2;
        if (at(i) == "(") i = skip_group(i);
        function = true;
        continue;
      }
      if (s == "<" && !initialiser && i > 0 && t_[i - 1].id) {
        i = skip_angles(i);
        continue;
      }
      if (s == "(") {
        if ((at(i + 1) == "*" || at(i + 1) == "&") && !function && !initialiser) {
          const size_t end = skip_group(i);
          for (size_t k = i + 2; k < end; ++k) {
            if (plain_name(t_[k]) && (at(k + 1) == ")" || at(k + 1) == "[" || at(k + 1) == "(")) {
              add(at(k), k);
              break;
            }
          }
          function = true;
          i = end;
          continue;
        }
        if (!function && !initialiser && i > 0 && plain_name(t_[i - 1]) && (i < 2 || (at(i - 2) != "::" && at(i - 2) != "~"))) {
          add(at(i - 1), i - 1);
        }
        function = true;
        i = skip_group(i);
        continue;
      }
      if (s == "{") {
        const size_t end = skip_group(i);
        if (function && !initialiser) return at(end) == ";" ? end + 1 : end;
        i = end;
        continue;
      }
      if (s == "[") {
        i = skip_group(i);
        continue;
      }
      if (s == "=") initialiser = true;
      if (s == ",") initialiser = false;
      if (plain_name(t_[i]) && !initialiser && !(function && !is_typedef) && (i == 0 || at(i - 1) != "::")) {
        const std::string &n = at(i + 1);
        if (n == ";" || n == "," || n == "=" || n == "[" || (n == "{" && i > 0 && t_[i - 1].id)) add(s, i);
      }
      ++i;
    }
    return i;
  }
};

/* Attributes would sit between a name and what tells it is one. */
void drop_attributes(std::vector<Token> &toks) {
  size_t out = 0;
  for (size_t i = 0; i < toks.size(); ++i) {
    const std::string &s = toks[i].text;
    size_t end = 0;
    const bool call = s == "__attribute__" || s == "__asm__" || s == "__declspec" || s == "alignas" ||
                      s == "noexcept" || s == "__attribute" || s == "throw" || s == "decltype" ||
                      s == "static_assert" || s == "__decltype" || s == "__typeof__";
    if (call && i + 1 < toks.size() && toks[i + 1].text == "(") end = i + 1;
    else if (s == "[" && i + 1 < toks.size() && toks[i + 1].text == "[") end = i;
    if (end) {
      int depth = 0;
      for (; end < toks.size(); ++end) {
        const std::string &e = toks[end].text;
        if (e == "(" || e == "[") ++depth;
        else if ((e == ")" || e == "]") && --depth == 0) break;
      }
      i = end;
      continue;
    }
    if (s == "noexcept") continue;
    if (out != i) toks[out] = std::move(toks[i]);
    ++out;
  }
  toks.resize(out);
}

struct Include {
  uint32_t line = 0;
  std::string spelled;
  bool angled = false;
  int target = -1;
};

struct File {
  std::string path;
  bool system = false;
  std::vector<Include> includes;
};

/* A function-like macro: what its arguments become. */
struct MacroDef {
  std::vector<std::string> params;
  std::vector<Token> body;
};

struct Unit {
  std::unordered_map<std::string, MacroDef> functions;
  std::vector<File> files; /* 0 is the main file */
  Declarations decls;
  std::unordered_map<std::string, FileSet> macros;
  Names self_macros; /* `#define x x`: clang reports no use of one */
  std::set<uint32_t> active; /* lines of the main file the preprocessor kept */
};

std::string normal(const std::string &p) {
  std::error_code ec;
  const auto abs = std::filesystem::absolute(p, ec);
  return ec ? p : abs.lexically_normal().string();
}

bool ends_in(const std::string &path, const std::string &name) {
  return path.size() > name.size() && path.compare(path.size() - name.size(), name.size(), name) == 0 &&
         path[path.size() - name.size() - 1] == '/';
}

bool ends_in_intrin(const std::string &path) {
  return path.size() > 8 && path.compare(path.size() - 8, 8, "intrin.h") == 0;
}

Unit parse_unit(const std::string &main_path, const std::string &preprocessed) {
  Unit u;
  std::unordered_map<std::string, int> ids;
  auto file_of = [&](const std::string &name) {
    const std::string p = normal(name);
    const auto it = ids.find(p);
    if (it != ids.end()) return it->second;
    ids[p] = static_cast<int>(u.files.size());
    u.files.push_back({p, false, {}});
    return ids[p];
  };
  file_of(main_path);
  std::vector<Token> toks;
  int current = 0;
  uint32_t line = 1;
  bool pending = false; /* the last directive was an #include of `current` */
  bool builtin = false;
  for (size_t pos = 0; pos < preprocessed.size();) {
    size_t end = preprocessed.find('\n', pos);
    if (end == std::string::npos) end = preprocessed.size();
    const std::string l = preprocessed.substr(pos, end - pos);
    pos = end + 1;
    if (l.size() > 2 && l[0] == '#' && l[1] == ' ' && std::isdigit(static_cast<unsigned char>(l[2]))) {
      const size_t open = l.find('"'), close = l.rfind('"');
      if (open == std::string::npos || close == open) continue;
      line = static_cast<uint32_t>(std::atol(l.c_str() + 2));
      const std::string name = l.substr(open + 1, close - open - 1);
      const std::string flags = l.substr(close + 1) + " ";
      builtin = name.empty() || name[0] == '<';
      if (builtin) continue;
      const int to = file_of(name);
      if (flags.find(" 3 ") != std::string::npos) u.files[to].system = true;
      if (pending && flags.find(" 1 ") != std::string::npos && !u.files[current].includes.empty()) {
        u.files[current].includes.back().target = to;
      }
      if (flags.find(" 1 ") != std::string::npos || flags.find(" 2 ") != std::string::npos) pending = false;
      current = to;
      continue;
    }
    if (l.compare(0, 8, "#include") == 0 || l.compare(0, 7, "#import") == 0) {
      if (current == 0) u.active.insert(line);
      const size_t open = l.find_first_of("\"<", 7);
      const size_t close = open == std::string::npos ? open : l.find(l[open] == '<' ? '>' : '"', open + 1);
      if (close != std::string::npos) {
        u.files[current].includes.push_back({line, l.substr(open + 1, close - open - 1), l[open] == '<', -1});
        pending = true;
      }
      ++line;
      continue;
    }
    if (current == 0 && l.find_first_not_of(" \t") != std::string::npos) u.active.insert(line);
    ++line;
    if (l.compare(0, 8, "#define ") == 0) {
      if (builtin) continue;
      size_t e = 8;
      while (e < l.size() && word_char(l[e])) ++e;
      const std::string name = l.substr(8, e - 8);
      u.macros[name].insert(current);
      if (l.compare(e, std::string::npos, " " + name) == 0) u.self_macros.insert(name);
      if (e < l.size() && l[e] == '(') {
        std::vector<Token> t;
        lex(l.substr(e), current, t);
        MacroDef def;
        size_t k = 1;
        for (; k < t.size() && t[k].text != ")"; ++k) {
          if (t[k].id) def.params.push_back(t[k].text);
          else if (t[k].text == "...") def.params.push_back("__VA_ARGS__");
        }
        if (k < t.size()) def.body.assign(t.begin() + static_cast<std::ptrdiff_t>(k) + 1, t.end());
        u.functions[name] = std::move(def);
      }
      continue;
    }
    if (l.empty() || l[0] == '#' || builtin) continue;
    pending = false;
    lex(l, current, toks);
  }
  /* A guarded header read before has no line marker. */
  for (File &f : u.files) {
    for (Include &inc : f.includes) {
      if (inc.target >= 0) continue;
      const std::string here = normal(f.path.substr(0, f.path.find_last_of('/') + 1) + inc.spelled);
      const auto near = ids.find(here);
      if (!inc.angled && near != ids.end()) {
        inc.target = near->second;
        continue;
      }
      for (size_t i = 1; i < u.files.size(); ++i) {
        if (u.files[i].path == inc.spelled || ends_in(u.files[i].path, inc.spelled)) {
          inc.target = static_cast<int>(i);
          break;
        }
      }
    }
  }
  drop_attributes(toks);
  Parser(toks, u.decls).run();
  return u;
}

/* The last unit parsed: the cleaner and then each header's googletest check
   read the same preprocessed text. */
const Unit &read_unit(const std::string &main_path, const std::string &preprocessed) {
  static Unit unit;
  static std::string path, text;
  static bool have = false;
  if (!have || main_path != path || preprocessed != text) {
    path = main_path;
    text = preprocessed;
    unit = parse_unit(path, text);
    have = true;
  }
  return unit;
}

/* Which parameters of each macro only make other tokens (`#x`, `a_##x`), or are
   handed on to such a parameter: what is written for one names nothing. */
std::unordered_map<std::string, std::vector<bool>> pasted_parameters(const Unit &u) {
  std::unordered_map<std::string, std::vector<bool>> out;
  for (const auto &[name, def] : u.functions) out[name].assign(def.params.size(), false);
  for (int round = 0; round < 4; ++round) {
    bool changed = false;
    for (const auto &[name, def] : u.functions) {
      const std::vector<Token> &b = def.body;
      for (size_t p = 0; p < def.params.size(); ++p) {
        if (out[name][p]) continue;
        bool used = false, plain = false;
        std::vector<std::pair<std::string, size_t>> calls; /* open calls and the argument */
        for (size_t i = 0; i < b.size(); ++i) {
          const std::string &t = b[i].text;
          if (t == "(") {
            calls.emplace_back(i && out.count(b[i - 1].text) ? b[i - 1].text : std::string(), 0);
          } else if (t == ")" && !calls.empty()) {
            calls.pop_back();
          } else if (t == "," && !calls.empty()) {
            ++calls.back().second;
          } else if (t == def.params[p]) {
            used = true;
            const bool pasted = (i > 0 && b[i - 1].text == "#") || (i + 2 < b.size() && b[i + 1].text == "#" && b[i + 2].text == "#");
            if (pasted) continue;
            if (!calls.empty() && !calls.back().first.empty()) {
              const std::vector<bool> &inner = out[calls.back().first];
              if (calls.back().second < inner.size() && inner[calls.back().second]) continue;
            }
            plain = true;
          }
        }
        if (used && !plain) out[name][p] = changed = true;
      }
    }
    if (!changed) break;
  }
  return out;
}

std::string read_file(const std::string &path) {
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), {});
}

/* The first `n` bytes: the rest of a system header is not looked at. */
std::string read_head(const std::string &path, size_t n) {
  std::ifstream in(path, std::ios::binary);
  std::string out(n, '\0');
  in.read(out.data(), static_cast<std::streamsize>(n));
  out.resize(static_cast<size_t>(in.gcount()));
  return out;
}

/* The standard table: a name, `std::` or not, and the headers that satisfy it. */
struct Standard {
  std::unordered_map<std::string, std::set<std::string>> headers;
  Names known; /* the headers the table speaks for */

  Standard() {
    auto words = [](const char *p, auto &&use) {
      while (*p) {
        const char *e = std::strchr(p, ' ');
        const std::string w = e ? std::string(p, e) : std::string(p);
        if (!w.empty()) use(w);
        p = e ? e + 1 : p + w.size();
      }
    };
    for (const auto &h : kCLibrary) {
      const std::string dot_h = std::string(h.header + 1) + ".h";
      known.insert(h.header);
      known.insert(dot_h);
      words(h.names, [&](const std::string &n) {
        headers[n].insert(h.header);
        headers[n].insert(dot_h);
        headers["std::" + n].insert(h.header);
      });
    }
    for (const auto &h : kCppLibrary) {
      known.insert(h.header);
      words(h.names, [&](const std::string &n) { headers["std::" + n].insert(h.header); });
    }
  }
};

/* What one direct include of the main file gives. */
struct Provider {
  Include inc;
  FileSet files, below;
  Names spellings; /* what the standard table may call it */
  bool used = false;
  bool keep = false;
};

struct IwyuNotes {
  std::string private_to;
  bool guarded = false;
};

IwyuNotes notes_of(const std::string &path) {
  IwyuNotes n;
  const std::string text = read_file(path);
  const size_t p = text.find("IWYU pragma: private, include ");
  if (p != std::string::npos) {
    const size_t open = text.find_first_of("\"<", p);
    const size_t close = open == std::string::npos ? open : text.find_first_of("\">", open + 1);
    if (close != std::string::npos) n.private_to = text.substr(open + 1, close - open - 1);
  }
  /* Guarded as clang sees it: nothing but pragmas comes before the guard. */
  std::vector<Token> lexed;
  lex(text.substr(0, 40000), 0, lexed);
  const std::vector<Token> &t = lexed; /* read-only: `d` and `macro` refer into it */
  for (size_t i = 0; i + 2 < t.size(); ++i) {
    if (t[i].text != "#") continue;
    const std::string &d = t[i + 1].text;
    if (d == "pragma") {
      if (t[i + 2].text == "once") n.guarded = true;
      if (!n.guarded) continue;
    }
    if (d == "ifndef" || d == "if") {
      const std::string &macro = d == "ifndef" ? t[i + 2].text
                                 : i + 4 < t.size() && t[i + 3].text == "defined" ? t[i + 4].text
                                                                                  : t[i + 2].text;
      for (size_t j = i + 3; j + 2 < t.size() && j < i + 9; ++j) {
        if (t[j].text == "#" && t[j + 1].text == "define" && t[j + 2].text == macro) n.guarded = true;
      }
    }
    break;
  }
  return n;
}

bool has_note(const std::string &line, const char *what) { return line.find(std::string("IWYU pragma: ") + what) != std::string::npos; }

/* The names of `@headername{...}` of an internal libstdc++ header. */
std::vector<std::string> header_names(const std::string &path) {
  std::vector<std::string> out;
  const std::string text = read_head(path, 4000);
  const size_t p = text.find("@headername{");
  if (p == std::string::npos) return out;
  std::string word;
  for (size_t i = p + 12; i < text.size(); ++i) {
    if (text[i] == ',' || text[i] == '}') {
      if (!word.empty()) out.push_back(word);
      word.clear();
      if (text[i] == '}') break;
    } else if (!std::isspace(static_cast<unsigned char>(text[i])) && text[i] != '*') {
      word += text[i];
    }
  }
  return out;
}

/* The standard header clang names for `symbol`, of those that declare it. */
std::string standard_header(const std::string &symbol, const std::set<std::string> &table) {
  static const Names posix = {"setenv",  "unsetenv",    "realpath",  "mkdtemp",       "mkstemp",
                              "popen",   "pclose",      "strsignal", "clock_gettime", "abort",
                              "fileno",  "fdopen",      "strdup",    "strndup",       "strcasecmp"};
  const bool in_std = symbol.compare(0, 5, "std::") == 0;
  const std::string name = symbol.substr(symbol.rfind(':') == std::string::npos ? 0 : symbol.rfind(':') + 1);
  const bool c_form = !in_std && posix.count(name) != 0;
  auto fits = [&](const std::string &h) {
    const bool dot_h = h.size() > 2 && h.compare(h.size() - 2, 2, ".h") == 0;
    return c_form ? dot_h : !dot_h;
  };
  for (const char *h : {"cstddef", "cstdint", "utility", "string_view", "string", "memory", "ios", "iterator",
                        "functional", "cstdlib", "cstdio", "cstring", "ctime", "cctype", "cmath", "exception",
                        "initializer_list", "ostream", "ratio"}) {
    if (table.count(h) != 0 && fits(h)) return h;
  }
  for (const std::string &h : table) {
    if (fits(h)) return h;
  }
  return table.empty() ? std::string() : *table.begin();
}

/* How an `#include` of `u.files[f]` is written from the main file.  A C
   library header that may not be included itself is named by its includer. */
std::string include_name(const Unit &u, int f, const std::string &main_path,
                         const std::function<bool(int)> &self_contained) {
  for (int hops = 0; hops < 8; ++hops) {
    const std::filesystem::path at(u.files[f].path);
    if (!u.files[f].system && at.parent_path() == std::filesystem::path(normal(main_path)).parent_path()) {
      return "\"" + at.filename().string() + "\"";
    }
    /* As clang, which keeps a guarded header whatever its comment says. */
    bool closed = u.files[f].system && u.files[f].path.find("/bits/") != std::string::npos;
    if (closed) {
      const std::string body = read_file(u.files[f].path);
      /* As clang, which keeps a guarded header whatever its comment says,
         unless it refuses to be included. */
      static const std::regex refuses("#[ \t]*error");
      closed = body.find(" directly") != std::string::npos && (!self_contained(f) || std::regex_search(body, refuses));
    }
    int includer = -1;
    for (size_t from = 0; from < u.files.size(); ++from) {
      for (const Include &inc : u.files[from].includes) {
        if (inc.target != f) continue;
        if (!closed) return inc.angled ? "<" + inc.spelled + ">" : "\"" + inc.spelled + "\"";
        if (includer < 0) includer = static_cast<int>(from);
      }
    }
    if (includer <= 0) break;
    f = includer;
  }
  return std::string();
}

}  // namespace

std::vector<Diagnostic> include_cleaner(const std::string &path, const std::string &text, const std::string &preprocessed,
                                        bool unused_includes, bool missing_includes,
                                        const std::string &ignore_headers,
                                        std::vector<IncludeRepeat> *uses,
                                        const std::map<std::pair<uint32_t, uint32_t>, std::string> *refs) {
  static const char *const kCheck = "misc-include-cleaner";
  std::vector<Diagnostic> out;
  if (preprocessed.empty()) return out;
  static const Standard standard;
  const Unit &u = read_unit(path, preprocessed);

  std::vector<std::regex> ignored;
  for (size_t p = 0; p < ignore_headers.size();) {
    size_t e = ignore_headers.find_first_of(";,", p);
    if (e == std::string::npos) e = ignore_headers.size();
    if (e > p) {
      try {
        ignored.emplace_back(ignore_headers.substr(p, e - p) + "$", std::regex::extended);
      } catch (const std::regex_error &) {
      }
    }
    p = e + 1;
  }
  auto is_ignored = [&](const std::string &p) {
    for (const std::regex &r : ignored) {
      if (std::regex_search(p, r)) return true;
    }
    return false;
  };

  /* The files of each direct include. */
  std::vector<std::string> lines;
  for (size_t p = 0; p <= text.size();) {
    size_t e = text.find('\n', p);
    if (e == std::string::npos) e = text.size();
    lines.push_back(text.substr(p, e - p));
    p = e + 1;
  }
  std::unordered_map<int, std::vector<std::string>> public_names;
  for (size_t i = 1; i < u.files.size(); ++i) {
    if (u.files[i].system) public_names[static_cast<int>(i)] = header_names(u.files[i].path);
  }
  std::unordered_map<int, IwyuNotes> notes;
  for (size_t i = 1; i < u.files.size(); ++i) {
    if (!u.files[i].system) notes[static_cast<int>(i)] = notes_of(u.files[i].path);
  }
  std::unordered_map<int, std::vector<std::string>> source_lines;
  auto exported = [&](int from, const Include &inc) {
    auto &ls = source_lines[from];
    if (ls.empty()) {
      const std::string s = read_file(u.files[from].path);
      for (size_t p = 0; p <= s.size();) {
        size_t e = s.find('\n', p);
        if (e == std::string::npos) e = s.size();
        ls.push_back(s.substr(p, e - p));
        p = e + 1;
      }
    }
    if (inc.line == 0 || inc.line > ls.size()) return false;
    if (has_note(ls[inc.line - 1], "export")) return true;
    for (size_t i = inc.line - 1; i-- > 0;) {
      if (has_note(ls[i], "end_exports")) break;
      if (has_note(ls[i], "begin_exports")) return true;
    }
    return false;
  };

  std::unordered_map<int, bool> guarded;
  auto self_contained = [&](int f) {
    const auto it = guarded.find(f);
    return it != guarded.end() ? it->second : guarded.emplace(f, notes_of(u.files[f].path).guarded).first->second;
  };

  auto owners = [&](const FileSet &of) {
    FileSet out;
    std::vector<int> todo(of.begin(), of.end());
    std::set<int> seen;
    while (!todo.empty()) {
      const int f = todo.back();
      todo.pop_back();
      if (!seen.insert(f).second) continue;
      bool moved = false;
      if (f != 0 && !u.files[f].system && !self_contained(f)) {
        for (size_t from = 0; from < u.files.size(); ++from) {
          for (const Include &inc : u.files[from].includes) {
            if (inc.target == f) todo.push_back(static_cast<int>(from)), moved = true;
          }
        }
      }
      if (!moved) out.insert(f);
    }
    return out;
  };

  std::vector<Provider> providers;
  for (const Include &inc : u.files[0].includes) {
    Provider p;
    p.inc = inc;
    p.spellings.insert(inc.spelled);
    std::vector<int> todo;
    if (inc.target >= 0) todo.push_back(inc.target);
    const bool system = inc.target >= 0 && u.files[inc.target].system;
    while (!todo.empty()) {
      const int f = todo.back();
      todo.pop_back();
      if (!p.files.insert(f).second) continue;
      for (const Include &sub : u.files[f].includes) {
        if (sub.target < 0) continue;
        const std::string &to = u.files[sub.target].path;
        /* The C library's private headers, and what a header exports. */
        const bool private_part = system && u.files[sub.target].system &&
                                  /* A guarded header of bits/ is one of its own to clang. */
                                  ((to.find("/bits/") != std::string::npos && !self_contained(sub.target)) ||
                                   to.find("/asm") != std::string::npos ||
                                   (to.find("/lib/gcc/") != std::string::npos && ends_in_intrin(to))) &&
                                  public_names[sub.target].empty();
        /* The C++ library's NAME.h wraps cNAME, which reads the C library's. */
        const std::string &own_name = inc.spelled;
        const bool wrapped = system && own_name.size() > 2 && own_name.compare(own_name.size() - 2, 2, ".h") == 0 &&
                             (sub.spelled == own_name || sub.spelled == "c" + own_name.substr(0, own_name.size() - 2));
        if (private_part || wrapped || (!u.files[f].system && exported(f, sub))) todo.push_back(sub.target);
      }
    }
    if (inc.target >= 0) {
      for (const auto &[f, names] : public_names) {
        if (std::find(names.begin(), names.end(), inc.spelled) != names.end()) p.files.insert(f);
      }
      for (const auto &[f, n] : notes) {
        if (n.private_to == inc.spelled) p.files.insert(f);
      }
    }
    if (inc.line >= 1 && inc.line <= lines.size()) {
      p.keep = has_note(lines[inc.line - 1], "keep") || has_note(lines[inc.line - 1], "export");
      for (size_t i = inc.line - 1; i-- > 0;) {
        if (has_note(lines[i], "end_keep") || has_note(lines[i], "end_exports")) break;
        if (has_note(lines[i], "begin_keep") || has_note(lines[i], "begin_exports")) {
          p.keep = true;
          break;
        }
      }
    }
    providers.push_back(std::move(p));
  }

  std::vector<Token> raw;
  lex(text, 0, raw);

  /* What the main file itself declares, the namespaces it opens or uses. */
  Names own, variables;
  for (const auto &[q, files] : u.decls.symbols) {
    if (files.count(0)) own.insert(q.substr(q.rfind(':') == std::string::npos ? 0 : q.rfind(':') + 1));
  }
  std::vector<std::string> used_namespaces;
  std::vector<std::vector<std::string>> scope_at(raw.size());
  std::unordered_map<std::string, std::string> aliases;
  {
    std::vector<std::string> scope;
    std::vector<size_t> braces; /* names each open brace added */
    size_t opening = 0;
    auto at = [&](size_t i) { return i < raw.size() ? raw[i].text : std::string(); };
    for (size_t i = 0; i < raw.size(); ++i) {
      const Token &t = raw[i];
      if (!t.directive) {
        if (t.text == "namespace" && (i == 0 || at(i - 1) != "using")) {
          size_t j = i + 1;
          std::vector<std::string> names;
          for (; j < raw.size() && (raw[j].id || at(j) == "::"); ++j) {
            if (raw[j].id) names.push_back(at(j));
          }
          if (at(j) == "{") {
            scope.insert(scope.end(), names.begin(), names.end());
            opening = names.size();
          } else if (at(j) == "=" && names.size() == 1) {
            std::string target;
            for (size_t k = j + 1; k < raw.size() && at(k) != ";"; ++k) {
              if (raw[k].id) target += (target.empty() ? "" : "::") + at(k);
            }
            aliases[names[0]] = target;
          }
        } else if (t.text == "using" && at(i + 1) == "namespace") {
          std::string name;
          for (size_t j = i + 2; j < raw.size() && at(j) != ";"; ++j) {
            if (raw[j].id) name += (name.empty() ? "" : "::") + at(j);
          }
          used_namespaces.push_back(name);
        } else if (t.text == "{") {
          braces.push_back(opening);
          opening = 0;
        } else if (t.text == "}" && !braces.empty()) {
          scope.resize(scope.size() - std::min(scope.size(), braces.back()));
          braces.pop_back();
        }
      }
      scope_at[i] = scope;
      /* A name after a type that something follows it which only a declaration has. */
      if (i == 0 || !plain_name(t)) continue;
      const Token &before = raw[i - 1];
      const bool type_before = plain_name(before) || before.text == "*" || before.text == "&" || before.text == ">" ||
                               before.text == "auto" || before.text == "int" || before.text == "char" ||
                               before.text == "bool" || before.text == "void" || before.text == "unsigned" ||
                               before.text == "long" || before.text == "double" || before.text == "float" ||
                               before.text == "class" || before.text == "struct" || before.text == "enum";
      const std::string next = at(i + 1);
      /* `a && f(x)` and `a > X` declare nothing: `&&` is two tokens, and a
         `>` ends a type only when a `<` opened it. */
      const bool logical = before.text == "&" && i > 1 && raw[i - 2].text == "&" && (next == "(" || next == ")");
      bool comparison = before.text == ">";
      for (size_t k = i - 1; comparison && k > 0; --k) {
        const std::string &s = raw[k - 1].text;
        if (s == ";" || s == "{" || s == "}" || s == "(") break;
        if (s == "<") comparison = false;
      }
      /* `p->flags & X)` and `(&X)` declare nothing: before a declarator's `*` or
         `&` stands a type, itself not a member or an operand. */
      bool operand = false;
      if (before.text == "*" || before.text == "&") {
        size_t k = i - 1;
        while (k > 0 && (raw[k].text == "*" || raw[k].text == "&" || raw[k].text == "const")) --k;
        const Token &type = raw[k];
        if (!type.id && type.text != ">") operand = true;
        while (k > 1 && raw[k - 1].text == "::" && raw[k - 2].id) k -= 2;
        static const Names kOperand = {".", "->", "=", "+", "-", "/", "|", "^", "!", "?", "%", "return"};
        operand |= type.id && (variables.count(type.text) != 0 || (k > 0 && kOperand.count(raw[k - 1].text) != 0));
      }
      if (type_before && !logical && !comparison && !operand && (next == "=" || next == ";" || next == "(" || next == "{" || next == "[" || next == ")" ||
                          next == "," || next == ":")) {
        own.insert(t.text);
        if (before.text != "class" && before.text != "struct" && before.text != "enum" && next != "(") variables.insert(t.text);
      }
      if (before.text == "define" || (before.text == "," && (next == ";" || next == "[" || next == "="))) {
        own.insert(t.text);
      }
      /* A later declarator of `int a, b, c;`: the first one follows a type. */
      if (before.text == "," && next == ",") {
        size_t k = i - 1;
        while (k >= 4 && plain_name(raw[k - 1]) && raw[k - 2].text == ",") k -= 2;
        /* At the start of a statement: `f(int32_t v, int8_t, int)` declares no `int8_t`. */
        static const Names kStarts = {";", "{", "}", "const", "static", "unsigned", "signed", "constexpr"};
        if (k >= 3 && variables.count(raw[k - 1].text) != 0 && raw[k - 2].id && kStarts.count(raw[k - 3].text) != 0) {
          own.insert(t.text);
        }
      }
    }
  }

  /* A header's `using namespace` is in force in the file that includes it. */
  for (const auto &[name, file] : u.decls.directives) {
    if (file > 0 && !u.files[file].system) used_namespaces.push_back(name);
  }

  /* Lines in a branch the preprocessor left out refer to nothing. */
  std::set<uint32_t> skipped;
  {
    std::vector<uint32_t> branch; /* the line of each open #if or #else */
    for (size_t i = 0; i + 1 < raw.size(); ++i) {
      if (!raw[i].directive || raw[i].text != "#") continue;
      const std::string &d = raw[i + 1].text;
      const uint32_t line = raw[i].line;
      const bool closes = d == "endif" || d == "else" || d == "elif";
      if (closes && !branch.empty()) {
        const auto kept = u.active.upper_bound(branch.back());
        if (kept == u.active.end() || *kept >= line) {
          for (uint32_t l = branch.back() + 1; l < line; ++l) skipped.insert(l);
        }
        branch.pop_back();
      }
      if (d == "if" || d == "ifdef" || d == "ifndef" || d == "else" || d == "elif") branch.push_back(line);
    }
  }

  const IncludeBlock block(path, text);
  /* clang-tidy adds a header at the first use it walks to: those of the
     declarations, then those of the macros. */
  struct Want {
    size_t diagnostic, at; /* the finding, and where in `order` it is */
    std::string name;
  };
  std::vector<Want> wants, macro_wants;
  auto add_include = [&](std::vector<Want> &to, size_t at, const std::string &symbol,
                         const std::set<std::string> *table, const FileSet &files) {
    std::string name;
    if (table != nullptr) {
      const std::string h = standard_header(symbol, *table);
      if (!h.empty()) name = "<" + h + ">";
    } else {
      for (int f : files) {
        /* A fragment (`.inc`) is no header to add. */
        if (f == 0 || (u.files[f].path.size() > 4 && u.files[f].path.compare(u.files[f].path.size() - 4, 4, ".inc") == 0)) {
          continue;
        }
        name = include_name(u, f, path, self_contained);
        break;
      }
    }
    if (!name.empty()) to.push_back({out.size() - 1, at, name});
  };
  Names reported;
  /* The providers that have one of `files`, or are a header of `symbol`; returns whether any does. */
  auto use = [&](const std::set<std::string> *table, const FileSet &files) {
    bool any = false;
    for (Provider &p : providers) {
      bool mine = false;
      if (table != nullptr) {
        for (const std::string &s : p.spellings) mine |= table->count(s) != 0;
      }
      /* A header the table does not speak for gives what it declares. */
      if (table == nullptr || !standard.known.count(p.inc.spelled)) {
        for (int f : files) mine |= p.files.count(f) != 0;
      }
      if (mine) p.used = true;
      any |= mine;
    }
    return any;
  };

  /* The order clang meets the names in: what a macro of the file spells comes
     where the macro is first used, and nowhere if it never is.  An argument a
     macro only pastes is no reference. */
  std::vector<size_t> order;
  std::vector<bool> none(raw.size(), false);
  {
    const auto pasted = pasted_parameters(u);
    std::unordered_map<std::string, std::pair<size_t, size_t>> bodies; /* macro -> its tokens */
    std::vector<std::string> in_macro(raw.size());
    for (size_t i = 0; i + 2 < raw.size(); ++i) {
      if (!raw[i].directive || raw[i].text != "#" || raw[i + 1].text != "define") continue;
      const std::string &name = raw[i + 2].text;
      size_t from = i + 3, end = i + 3;
      while (end < raw.size() && raw[end].directive && !(raw[end].text == "#" && raw[end].col <= raw[i].col &&
                                                       raw[end].line > raw[i].line)) {
        ++end;
      }
      std::set<std::string> params;
      if (from < end && raw[from].text == "(" && raw[from].offset == raw[i + 2].offset + name.size()) {
        for (; from < end && raw[from].text != ")"; ++from) params.insert(raw[from].text);
        if (from < end) ++from;
      }
      for (size_t k = i; k < from; ++k) none[k] = true;
      for (size_t k = from; k < end; ++k) {
        if (params.count(raw[k].text) || (raw[k - 1].text == "#") || (k + 2 < end && raw[k + 1].text == "#" && raw[k + 2].text == "#")) {
          none[k] = true;
        }
        in_macro[k] = name;
      }
      bodies[name] = {from, end};
      i = end - 1;
    }
    std::unordered_map<std::string, size_t> first_use;
    std::vector<std::pair<std::string, size_t>> todo;
    for (size_t i = 0; i < raw.size(); ++i) {
      if (raw[i].directive || !raw[i].id || skipped.count(raw[i].line)) continue;
      if (bodies.count(raw[i].text)) todo.emplace_back(raw[i].text, i);
      const auto p = pasted.find(raw[i].text);
      if (p == pasted.end() || i + 1 >= raw.size() || raw[i + 1].text != "(") continue;
      int depth = 0;
      size_t arg = 0;
      for (size_t k = i + 1; k < raw.size(); ++k) {
        const std::string &t = raw[k].text;
        if (t == "(" || t == "[" || t == "{") {
          ++depth;
        } else if (t == ")" || t == "]" || t == "}") {
          if (--depth == 0) break;
        } else if (t == "," && depth == 1) {
          ++arg;
        } else if (arg < p->second.size() && p->second[arg]) {
          none[k] = true;
        }
      }
    }
    for (size_t n = 0; n < todo.size(); ++n) {
      const auto [name, at] = todo[n];
      const auto it = first_use.find(name);
      if (it != first_use.end() && it->second <= at) continue;
      first_use[name] = at;
      for (size_t k = bodies[name].first; k < bodies[name].second; ++k) {
        if (raw[k].id && bodies.count(raw[k].text)) todo.emplace_back(raw[k].text, at);
      }
    }
    std::vector<std::pair<size_t, size_t>> keyed;
    for (size_t i = 0; i < raw.size(); ++i) {
      if (none[i]) continue;
      size_t at = i;
      if (!in_macro[i].empty()) {
        const auto it = first_use.find(in_macro[i]);
        if (it == first_use.end()) continue;
        at = it->second;
      }
      keyed.emplace_back(at, i);
    }
    std::sort(keyed.begin(), keyed.end());
    for (const auto &k : keyed) order.push_back(k.second);
  }

  for (size_t i = 0; i + 1 < raw.size(); ++i) {
    if (raw[i].text != "alignas" || raw[i + 1].text != "(") continue;
    int depth = 0;
    for (size_t k = i + 1; k < raw.size(); ++k) {
      none[k] = true;
      if (raw[k].text == "(") ++depth;
      else if (raw[k].text == ")" && --depth == 0) break;
    }
  }
  order.erase(std::remove_if(order.begin(), order.end(), [&](size_t i) { return none[i]; }), order.end());

  size_t chain_end = 0; /* past the qualified name last looked at */
  size_t chain_start = 0;
  for (size_t n = 0; n < order.size(); ++n) {
    const size_t i = order[n];
    const Token &first = raw[i];
    if (i > chain_start && i < chain_end) continue;
    if (!plain_name(first) || skipped.count(first.line)) continue;
    const std::string before = i ? raw[i - 1].text : std::string();
    if (before == "." || before == "->") continue;
    if (before == "::" && i > 1 && (raw[i - 2].id || raw[i - 2].text == ">")) continue; /* inside a chain */
    const bool global = before == "::";
    std::vector<size_t> chain = {i};
    while (chain.back() + 2 < raw.size() && raw[chain.back() + 1].text == "::" && raw[chain.back() + 2].id) {
      chain.push_back(chain.back() + 2);
    }

    /* A macro wins over any declaration of the name. */
    /* What the front end found a call here to be of. */
    const std::string *named_function = nullptr;
    if (refs != nullptr) {
      const auto it = refs->find({first.line, first.col});
      if (it != refs->end()) named_function = &it->second;
    }
    /* A member function, which hides whatever has its name outside. */
    if (named_function != nullptr && chain.size() == 1 && !global &&
        named_function->compare(named_function->size() - 2, 2, " m") == 0) {
      continue;
    }

    const auto macro = u.macros.find(first.text);
    if (macro != u.macros.end() && !macro->second.count(0)) {
      const auto t = standard.headers.find(first.text);
      const bool provided = use(t == standard.headers.end() ? nullptr : &t->second, macro->second);
      if (!provided && !own.count(first.text) && !u.self_macros.count(first.text) &&
          reported.insert(first.text).second && missing_includes) {
        out.push_back({path, first.line, first.col, kCheck,
                       "no header providing \"" + first.text + "\" is directly included", {}, false});
        add_include(macro_wants, 2 * n, first.text, t == standard.headers.end() ? nullptr : &t->second, macro->second);
      }
      continue;
    }

    /* Namespaces the table places whole. */
    static const std::unordered_set<std::string> kWhole = {
        "std::chrono", "std::filesystem", "std::this_thread", "std::ranges", "std::views", "std::placeholders",
        "std::regex_constants", "std::literals", "std::pmr", "std::execution"};
    const std::set<std::string> *within = nullptr;
    std::string written;
    for (size_t k = 0; k < chain.size(); ++k) {
      std::string part = raw[chain[k]].text;
      if (k == 0) {
        const auto a = aliases.find(part);
        if (a != aliases.end()) part = a->second;
      }
      written += (k ? "::" : "") + part;
      const Token &name = raw[chain[k]];
      std::vector<std::string> candidates;
      if (!global) {
        std::string prefix;
        for (const std::string &s : scope_at[i]) {
          prefix += s + "::";
          candidates.push_back(prefix + written);
        }
        std::reverse(candidates.begin(), candidates.end());
        for (const std::string &n : used_namespaces) candidates.push_back(n + "::" + written);
      }
      candidates.push_back(written);
      std::string symbol;
      const std::set<std::string> *table = nullptr;
      FileSet files;
      bool in_main = false;
      for (const std::string &c : candidates) {
        const auto t = standard.headers.find(c);
        const auto d = u.decls.symbols.find(c);
        /* A name in std the headers read do not declare is still the table's. */
        if (t == standard.headers.end() && d == u.decls.symbols.end()) continue;
        if (k + 1 < chain.size() && kWhole.count(c)) {
          within = &t->second;
          break;
        }
        if (d != u.decls.symbols.end()) {
          files = d->second;
          in_main = files.count(0) != 0;
        }
        if (t != standard.headers.end()) table = &t->second;
        symbol = c;
        break;
      }
      if (symbol.empty()) continue;
      if (within != nullptr && table == nullptr) table = within;
      /* std::move over a range is <algorithm>'s. */
      static const std::set<std::string> kAlgorithm = {"algorithm"};
      if (symbol == "std::move" && chain[k] + 1 < raw.size() && raw[chain[k] + 1].text == "(") {
        int depth = 0, commas = 0;
        for (size_t j = chain[k] + 1; j < raw.size(); ++j) {
          const std::string &s = raw[j].text;
          if (s == "(" || s == "[" || s == "{") ++depth;
          else if ((s == ")" || s == "]" || s == "}") && --depth == 0) break;
          else if (s == "," && depth == 1) ++commas;
        }
        if (commas >= 2) table = &kAlgorithm;
      }
      /* What a header with no guard declares is its includer's. */
      files = owners(files);
      if (files.count(0)) in_main = true;
      files.erase(0);
      /* `throw T{...}`: clang says nothing of a braced temporary made by a
         constructor, nor of the class after it. */
      if (k + 1 == chain.size() && chain[k] + 1 < raw.size() && raw[chain[k] + 1].text == "{" &&
          u.decls.constructed.count(name.text) != 0 && (before == "throw" || before == "return" || before == "=" ||
                                                        before == "(" || before == ",")) {
        reported.insert(symbol);
      }
      const bool provided = use(table, files);
      /* A call the front end resolved is of no variable of the same name. */
      const bool local = chain.size() == 1 && !global && named_function == nullptr && own.count(name.text) != 0;
      /* A global name of the table may be written without the header declaring it. */
      const bool library = symbol.compare(0, 5, "std::") == 0;
      /* A std name the table lacks could come from several headers. */
      const bool unsure = library && table == nullptr;
      if (!provided && !in_main && !local && !unsure && (table != nullptr || !files.empty()) &&
          missing_includes) {
        /* A specialization the library declares apart is another declaration. */
        const bool vector_bool = symbol == "std::vector" && chain[k] + 2 < raw.size() &&
                                 raw[chain[k] + 1].text == "<" && raw[chain[k] + 2].text == "bool";
        const bool fresh = reported.insert(vector_bool ? "std::vector<bool>" : symbol).second;
        Diagnostic d{path, name.line, name.col, kCheck,
                     "no header providing \"" + symbol + "\" is directly included", {}, false};
        if (fresh) {
          out.push_back(d);
          /* A qualified declarator is walked before the return type it follows. */
          size_t at = n, early = 0;
          const size_t last = chain.back();
          if (chain.size() > 1 && i > 0 && last + 1 < raw.size() && raw[last + 1].text == "(" &&
              (raw[i - 1].id || before == "*" || before == "&" || before == "&&" || before == ">")) {
            while (at > 0 && order[at - 1] + 1 == order[at] && raw[order[at - 1]].text != ";" &&
                   raw[order[at - 1]].text != "{" && raw[order[at - 1]].text != "}" && !raw[order[at - 1]].directive) {
              --at;
            }
            early = at > 0;
          }
          add_include(wants, 2 * at - early, symbol, table, files);
        }
        /* `T::make()` names T, not a function. */
        if (uses != nullptr && k + 1 == chain.size()) {
          uses->push_back({symbol, first.line, first.col, std::move(d), fresh});
        }
      }
      break;
    }
    chain_start = i;
    chain_end = chain.back() + 1;
  }

  std::stable_sort(wants.begin(), wants.end(), [](const Want &a, const Want &b) { return a.at < b.at; });
  wants.insert(wants.end(), macro_wants.begin(), macro_wants.end());
  std::set<std::string> added;
  for (const Want &w : wants) {
    if (added.insert(w.name).second) {
      out[w.diagnostic].fixes.push_back({block.offset_for(w.name), 0, "#include " + w.name + "\n"});
    }
  }

  if (!unused_includes) return out;

  /* An include stays if any name spelled anywhere could be one of its own. */
  /* A C header may also be read for what the headers below it declare. */
  for (Provider &p : providers) {
    const std::string &n = p.inc.spelled;
    const bool c_header = (n.size() > 2 && n.compare(n.size() - 2, 2, ".h") == 0) ||
                          (standard.known.count(n) != 0 && standard.known.count(n.substr(1) + ".h") != 0);
    if (!c_header || p.inc.target < 0 || !u.files[p.inc.target].system) continue;
    std::vector<int> todo = {p.inc.target};
    while (!todo.empty()) {
      const int f = todo.back();
      todo.pop_back();
      for (const Include &sub : u.files[f].includes) {
        if (sub.target >= 0 && u.files[sub.target].system && p.below.insert(sub.target).second) {
          todo.push_back(sub.target);
        }
      }
    }
  }
  Names spelled;
  bool news = false, spaceship = false, type_id = false, pair_members = false, literals = false;
  for (size_t i = 0; i < raw.size(); ++i) {
    const std::string &s = raw[i].text;
    const std::string before = i ? raw[i - 1].text : std::string();
    if (raw[i].id && before != "." && before != "->") spelled.insert(s);
    else if (s == "first" || s == "second") pair_members = true;
    news |= s == "new" && !raw[i].directive;
    spaceship |= s == "<" && i + 2 < raw.size() && raw[i + 1].text == "=" && raw[i + 2].text == ">";
    type_id |= s == "typeid";
    literals |= s.size() > 9 && s.compare(s.size() - 9, 9, "_literals") == 0;
  }
  /* Headers that serve what the file does not spell: an implicit type, a
     literal suffix or an operator. */
  auto implicit = [&](const std::string &h) {
    return h == "initializer_list" || (h == "new" && news) || (h == "compare" && spaceship) ||
           (h == "typeinfo" && type_id) || (h == "utility" && pair_members) ||
           (h == "string_view" && spelled.count("string")) || (h == "sys/syscall.h" && spelled.count("syscall")) ||
           (literals && (h == "complex" || h == "chrono" || h == "string" || h == "string_view"));
  };
  const std::filesystem::path main_path(path);
  const std::string stem = main_path.stem().string();
  for (Provider &p : providers) {
    const Include &inc = p.inc;
    if (p.used || p.keep || inc.target <= 0) continue;
    const File &target = u.files[inc.target];
    if (is_ignored(target.path)) continue;
    /* The header a source file implements. */
    if (std::filesystem::path(inc.spelled).stem().string() == stem) continue;
    if (implicit(inc.spelled)) continue;
    /* Only a header that may be read twice is judged, and none of the compiler's own. */
    if (!notes_of(target.path).guarded || target.path.find("/lib/gcc/") != std::string::npos) continue;
    const bool is_standard = standard.known.count(inc.spelled) != 0;
    if (!is_standard) {
      /* Something used without naming it. */
      bool silent = false;
      for (int f : p.files) silent |= u.decls.specialising.count(f) != 0;
      if (silent && !target.system) continue;
    }
    bool named = false;
    for (const std::string &s : spelled) {
      if (is_standard) {
        const auto t = standard.headers.find("std::" + s);
        const auto c = standard.headers.find(s);
        /* Unqualified, under a using directive or by argument-dependent lookup. */
        for (const auto *h : {&t, &c}) {
          if (*h != standard.headers.end() && (*h)->second.count(inc.spelled) && !used_namespaces.empty()) named = true;
        }
        continue;
      }
      const auto macro = u.macros.find(s);
      if (macro != u.macros.end()) {
        for (int f : macro->second) named |= p.files.count(f) != 0;
      }
      const auto q = u.decls.by_last.find(s);
      if (q != u.decls.by_last.end() && !named) {
        for (const std::string &n : q->second) {
          /* A std name the table places elsewhere is not this header's. */
          if (standard.headers.count(n)) continue;
          const auto sym = u.decls.symbols.find(n);
          if (sym == u.decls.symbols.end()) continue;
          for (int f : sym->second) named |= p.files.count(f) != 0;
        }
      }
      if (named) break;
    }
    for (const std::string &s : spelled) {
      break;
      if (standard.headers.count(s)) continue;
      const auto macro = u.macros.find(s);
      const auto d = u.decls.symbols.find(s);
      for (int f : p.below) {
        named |= (macro != u.macros.end() && macro->second.count(f)) || (d != u.decls.symbols.end() && d->second.count(f));
      }
    }
    if (named) continue;
    uint32_t col = 1;
    if (inc.line >= 1 && inc.line <= lines.size()) {
      const size_t hash = lines[inc.line - 1].find('#');
      if (hash != std::string::npos) col = static_cast<uint32_t>(hash + 1);
    }
    out.push_back({path, inc.line, col, kCheck,
                   "included header " + inc.spelled.substr(inc.spelled.find_last_of('/') + 1) + " is not used directly",
                   {}, false});
  }
  return out;
}

bool may_use_test_case(const std::string &text) {
  for (const char *part : {"TestCase", "test_case", "TEST_CASE"}) {
    if (text.find(part) != std::string::npos) return true;
  }
  return false;
}

std::vector<Diagnostic> upgrade_googletest_case(const std::string &path, const std::string &text,
                                                const std::string &preprocessed) {
  std::vector<Diagnostic> out;
  if (!may_use_test_case(text)) return out;
  const Unit &u = read_unit(path, preprocessed);
  auto declared = [&](const char *q) { return u.decls.symbols.count(q) != 0; };
  auto report = [&](const Token &t) {
    out.push_back({path, t.line, t.col, "google-upgrade-googletest-case",
                   "Google Test APIs named with 'case' are deprecated; use equivalent APIs named with 'suite'",
                   {}, false});
  };
  std::vector<Token> raw;
  lex(text, 0, raw);
  auto at = [&](size_t i) { return i < raw.size() ? raw[i].text : std::string(); };

  /* The macros, when googletest's typed-test header is what defines them. */
  static const Names kMacros = {"TYPED_TEST_CASE", "TYPED_TEST_CASE_P", "REGISTER_TYPED_TEST_CASE_P",
                                "INSTANTIATE_TYPED_TEST_CASE_P", "INSTANTIATE_TEST_CASE_P"};
  Names macros;
  for (const std::string &m : kMacros) {
    const auto it = u.macros.find(m);
    if (it == u.macros.end()) continue;
    for (int f : it->second) {
      if (ends_in(u.files[f].path, "gtest/gtest-typed-test.h")) macros.insert(m);
    }
  }

  /* The members with a `suite` twin, and the gtest class each belongs to. */
  static const std::unordered_map<std::string, std::string> kMembers = {
      {"SetUpTestCase", "Test"},
      {"TearDownTestCase", "Test"},
      {"test_case_name", "TestInfo"},
      {"current_test_case", "UnitTest"},
      {"successful_test_case_count", "UnitTest"},
      {"failed_test_case_count", "UnitTest"},
      {"total_test_case_count", "UnitTest"},
      {"test_case_to_run_count", "UnitTest"},
      {"GetTestCase", "UnitTest"},
      {"OnTestCaseStart", "TestEventListener"},
      {"OnTestCaseEnd", "TestEventListener"},
  };
  const bool gtest = declared("testing::Test") && declared("testing::TestSuite");
  std::function<bool(const std::string &, const std::string &, int)> derives = [&](const std::string &c,
                                                                                  const std::string &base, int depth) {
    if (c == base) return true;
    const auto it = u.decls.bases.find(c);
    if (it == u.decls.bases.end() || depth > 20) return false;
    for (const std::string &b : it->second) {
      if (derives(b, base, depth + 1)) return true;
    }
    return false;
  };

  /* The class each token is in, by its braces or a qualified definition. */
  std::vector<std::string> in_class(raw.size()), in_body(raw.size()), space(raw.size());
  bool using_testing = false, using_case = false, own_case = false;
  {
    struct Open {
      std::string cls, body, ns;
    };
    std::vector<Open> stack = {{"", "", ""}};
    Open next;
    bool pending = false;
    for (size_t i = 0; i < raw.size(); ++i) {
      const Token &t = raw[i];
      in_class[i] = stack.back().cls;
      in_body[i] = stack.back().body;
      space[i] = stack.back().ns;
      if (t.directive) continue;
      if (t.text == "using" && at(i + 1) == "namespace") {
        using_testing |= at(i + 2) == "testing" || (at(i + 2) == "::" && at(i + 3) == "testing");
      } else if (t.text == "using") {
        for (size_t j = i + 1; j < raw.size() && at(j) != ";"; ++j) {
          using_case |= at(j) == "testing" && at(j + 1) == "::" && at(j + 2) == "TestCase";
        }
      }
      if (t.text == "class" || t.text == "struct") {
        if (i + 1 < raw.size() && raw[i + 1].id) {
          size_t j = i + 2;
          while (j < raw.size() && at(j) != "{" && at(j) != ";" && at(j) != ")" && at(j) != "=") ++j;
          if (at(j) == "{") {
            next = {at(i + 1), at(i + 1), stack.back().ns};
            pending = true;
            own_case |= at(i + 1) == "TestCase";
          }
        }
      } else if (t.text == "namespace" && (i == 0 || at(i - 1) != "using")) {
        next = {stack.back().cls, stack.back().body, stack.back().ns};
        for (size_t j = i + 1; j < raw.size() && (raw[j].id || at(j) == "::"); ++j) {
          if (raw[j].id) next.ns = at(j);
        }
        pending = true;
      } else if (!pending && t.id && at(i + 1) == "::" && stack.back().body.empty()) {
        /* `X::f(...) ... {` at namespace scope */
        size_t j = i + 2;
        if (at(j) == "~") ++j;
        if (at(j + 1) == "(") {
          int depth = 0;
          size_t k = j + 1;
          for (; k < raw.size(); ++k) {
            if (at(k) == "(") ++depth;
            else if (at(k) == ")" && --depth == 0) break;
          }
          while (k < raw.size() && at(k) != "{" && at(k) != ";") ++k;
          if (at(k) == "{") {
            next = {"", t.text, stack.back().ns};
            pending = true;
          }
        }
      }
      if (t.text == "{") {
        stack.push_back(pending ? next : Open{"", stack.back().body, stack.back().ns});
        pending = false;
      } else if (t.text == "}" && stack.size() > 1) {
        stack.pop_back();
      }
    }
  }
  /* Members of these names that the file gives its other classes. */
  Names foreign;
  for (size_t i = 1; i < raw.size(); ++i) {
    const auto m = kMembers.find(raw[i].text);
    if (m == kMembers.end() || in_class[i].empty() || at(i + 1) != "(") continue;
    if (raw[i - 1].id && !derives(in_class[i], m->second, 0)) foreign.insert(raw[i].text);
  }

  for (size_t i = 0; i < raw.size(); ++i) {
    const Token &t = raw[i];
    if (!t.id) continue;
    if (macros.count(t.text)) {
      /* Not in another macro's body: the warning belongs where that is used. */
      size_t h = i;
      while (h > 0 && raw[h - 1].directive && raw[h - 1].line == t.line) --h;
      const std::string directive = t.directive ? at(h + 1) : std::string();
      if (directive == "ifdef" || directive == "ifndef") report(raw[h + 1]);
      else if (directive != "define") report(t);
      continue;
    }
    if (!gtest || t.directive) continue;
    const std::string before = i ? at(i - 1) : std::string();
    const bool qualified = before == "::" && i > 1 && raw[i - 2].id;
    const std::string qualifier = qualified ? at(i - 2) : std::string();
    if (t.text == "TestCase") {
      if (before == "." || before == "->" || before == "class" || before == "struct" || !declared("testing::TestCase")) {
        continue;
      }
      if (qualified ? qualifier == "testing" : !own_case && (space[i] == "testing" || using_testing || using_case)) {
        report(t);
      }
      continue;
    }
    const auto m = kMembers.find(t.text);
    if (m == kMembers.end()) continue;
    const std::string &owner = m->second;
    if (!declared(("testing::" + owner).c_str())) continue;
    if (qualified) {
      if (derives(qualifier, owner, 0)) report(t);
    } else if (before == "." || before == "->") {
      if (before == "->" && at(i - 2) == "this") {
        if (derives(in_body[i], owner, 0)) report(t);
      } else if (at(i + 1) == "(" && i > 1) {
        /* What the file declares the receiver as, if it does. */
        std::string type;
        for (size_t j = i - 2; raw[i - 2].id && j-- > 1;) {
          if (at(j + 1) != at(i - 2)) continue;
          size_t k = j;
          while (k > 0 && (at(k) == "*" || at(k) == "&" || at(k) == "const")) --k;
          if (plain_name(raw[k])) {
            type = at(k);
            break;
          }
        }
        const bool known = u.decls.bases.count(type) != 0 || u.decls.symbols.count("testing::" + type) != 0;
        if (known ? derives(type, owner, 0) : !foreign.count(t.text)) report(t);
      }
    } else if (at(i + 1) == "(" && !in_body[i].empty() && derives(in_body[i], owner, 0)) {
      report(t);
    }
  }
  return out;
}

}  // namespace edgtidy
