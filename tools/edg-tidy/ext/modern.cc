/* modern: see ext.h.  The semantic checks are in modern.inc. */
#include <cctype>
#include <cstdio>
#include <set>

#include "ext.h"

namespace edgtidy {
namespace {

/* ---- a small lexer for readability-redundant-typename ------------------- */

struct Word {
  std::string text;
  unsigned line, col;
};

/* The file's tokens: names, numbers and punctuation, without comments,
   literals or preprocessor lines. */
std::vector<Word> words_of(const std::string &t) {
  std::vector<Word> out;
  unsigned line = 1;
  size_t line_start = 0;
  bool at_line_start = true;
  auto newline = [&](size_t i) {
    ++line;
    line_start = i + 1;
  };
  for (size_t i = 0; i < t.size();) {
    const char c = t[i];
    if (c == '\n') {
      newline(i++);
      at_line_start = true;
    } else if (isspace((unsigned char)c)) {
      ++i;
    } else if (c == '#' && at_line_start) {
      while (i < t.size() && t[i] != '\n') {
        if (t[i] == '\\' && i + 1 < t.size() && t[i + 1] == '\n') newline(++i);
        ++i;
      }
    } else if (c == '/' && i + 1 < t.size() && t[i + 1] == '/') {
      while (i < t.size() && t[i] != '\n') ++i;
    } else if (c == '/' && i + 1 < t.size() && t[i + 1] == '*') {
      for (i += 2; i < t.size() && !(t[i] == '*' && i + 1 < t.size() && t[i + 1] == '/'); ++i) {
        if (t[i] == '\n') newline(i);
      }
      i += 2;
    } else if (c == '"' || c == '\'') {
      for (++i; i < t.size() && t[i] != c && t[i] != '\n'; ++i) {
        if (t[i] == '\\') ++i;
      }
      ++i;
      at_line_start = false;
    } else {
      size_t n = 1;
      if (isalnum((unsigned char)c) || c == '_') {
        while (i + n < t.size() && (isalnum((unsigned char)t[i + n]) || t[i + n] == '_')) ++n;
      } else if (c == ':' && i + 1 < t.size() && t[i + 1] == ':') {
        n = 2;
      }
      out.push_back({t.substr(i, n), line, unsigned(i - line_start + 1)});
      i += n;
      at_line_start = false;
    }
  }
  return out;
}

struct Typename {
  unsigned line, col;
  bool needs_cxx20;
};

bool is_name(const std::string &s) {
  return !s.empty() && (isalpha((unsigned char)s[0]) || s[0] == '_');
}

std::vector<Typename> find_typenames(const std::vector<Word> &w) {
  const size_t n = w.size();
  auto at = [&](size_t i) -> const std::string & {
    static const std::string none;
    return i < n ? w[i].text : none;
  };
  /* names that depend on a template parameter, and names that cannot */
  std::set<std::string> params, fixed = {"std"};
  for (size_t i = 0; i < n; ++i) {
    if (w[i].text == "namespace" && is_name(at(i + 1))) fixed.insert(at(i + 1));
    if (w[i].text == "template" && at(i + 1) == "<") {
      int depth = 0;
      for (size_t k = i + 1; k < n; ++k) {
        if (w[k].text == "<") ++depth;
        if (w[k].text == ">" && --depth == 0) break;
        if ((w[k].text == "typename" || w[k].text == "class" || w[k].text == "auto" || w[k].text == "int" ||
             w[k].text == "size_t") &&
            depth == 1) {
          size_t m = k + 1;
          while (at(m) == ".") ++m;
          if (is_name(at(m)) && at(m) != "typename") params.insert(at(m));
        }
      }
    }
  }
  /* what each open brace belongs to: 'n'amespace, 'c'lass or 'o'ther */
  std::vector<char> braces;
  auto scope = [&] { return braces.empty() ? 'n' : braces.back(); };
  std::vector<std::pair<std::string, size_t>> parens; /* the name before each '(' */
  for (size_t i = 0; i < n; ++i) {
    if ((w[i].text == "class" || w[i].text == "struct" || w[i].text == "union") && is_name(at(i + 1)) &&
        !(i > 0 && (w[i - 1].text == "<" || w[i - 1].text == ",")) && !params.count(at(i + 1))) {
      fixed.insert(at(i + 1));
    }
  }
  std::vector<Typename> out;
  size_t head = 0; /* start of the current declaration */
  for (size_t i = 0; i < n; ++i) {
    const std::string &t = w[i].text;
    if (t == "{") {
      char kind = 'o';
      for (size_t k = head; k < i; ++k) {
        if (w[k].text == "namespace") kind = 'n';
        if (w[k].text == "class" || w[k].text == "struct" || w[k].text == "union") kind = 'c';
        if (w[k].text == "(" || w[k].text == "=") kind = 'o';
        if (w[k].text == "<") {
          int depth = 0;
          for (; k < i; ++k) {
            if (w[k].text == "<") ++depth;
            if (w[k].text == ">" && --depth == 0) break;
          }
        }
      }
      if (scope() == 'o') kind = 'o';
      braces.push_back(kind);
      head = i + 1;
    } else if (t == "}") {
      if (!braces.empty()) braces.pop_back();
      head = i + 1;
    } else if (t == ";" && parens.empty()) {
      head = i + 1;
    } else if (t == "(") {
      parens.push_back({i > 0 ? w[i - 1].text : "", i});
    } else if (t == ")") {
      if (!parens.empty()) parens.pop_back();
    }
    if (t != "typename") continue;
    /* a qualified name must follow; a template parameter is not one */
    size_t k = i + 1;
    bool qualified = false, dependent = false;
    int depth = 0;
    bool chain_start = true;
    for (; k < n; ++k) {
      const std::string &s = w[k].text;
      if (s == "::") {
        qualified = true;
        chain_start = false;
        continue;
      }
      if (s == "<") {
        ++depth;
        chain_start = true;
        continue;
      }
      if (depth > 0 && s == ">") {
        --depth;
        chain_start = false;
        continue;
      }
      if (depth > 0) {
        if (is_name(s)) {
          static const std::set<std::string> builtin = {"int",    "char", "bool",     "void",     "long",
                                                        "short",  "float", "double",  "unsigned", "signed",
                                                        "const",  "size_t", "wchar_t", "volatile", "template"};
          if (chain_start && at(k + 1) != "::" && !builtin.count(s) && !fixed.count(s)) dependent = true;
          if (chain_start && at(k + 1) == "::" && !fixed.count(s)) dependent = true;
          if (params.count(s)) dependent = true;
          if (s == "typename") dependent = true;
          chain_start = s == "const" || s == "volatile";
        } else {
          chain_start = true;
        }
        continue;
      }
      if (!is_name(s)) break;
      if (s == "template") continue;
      if (chain_start && !fixed.count(s)) dependent = true;
      chain_start = false;
      if (at(k + 1) != "::" && at(k + 1) != "<") {
        ++k;
        break;
      }
    }
    if (!qualified) continue;
    if (!dependent) {
      out.push_back({w[i].line, w[i].col, false});
      continue;
    }
    /* C++20: places where a type is the only thing that can stand */
    bool implicit = false;
    size_t p = i;
    static const std::set<std::string> specifiers = {"static",  "inline",   "constexpr", "virtual", "explicit",
                                                     "const",   "volatile", "mutable",   "friend",  "extern"};
    while (p > 0 && specifiers.count(w[p - 1].text)) --p;
    const std::string prev = p > 0 ? w[p - 1].text : "";
    if (prev == "typedef") implicit = true;
    if (prev == "=" && p >= 3 && w[p - 3].text == "using") implicit = true;
    if (prev == "new") implicit = true;
    if (prev == "<" && p >= 2 && w[p - 2].text.size() > 5 &&
        w[p - 2].text.compare(w[p - 2].text.size() - 5, 5, "_cast") == 0) {
      implicit = true;
    }
    if (parens.empty() && scope() != 'o') {
      if (prev.empty() || prev == ";" || prev == "{" || prev == "}") implicit = true;
      if (prev == ":" && p >= 2 &&
          (w[p - 2].text == "public" || w[p - 2].text == "private" || w[p - 2].text == "protected")) {
        implicit = true;
      }
      if (prev == ">") implicit = true; /* after a template header */
    }
    /* a parameter of a member function, or of a qualified name */
    if (!parens.empty() && (prev == "(" || prev == ",") && parens.back().second > 1) {
      const size_t open = parens.back().second;
      const bool member = scope() == 'c' && parens.size() == 1;
      if (member || (scope() == 'n' && parens.size() == 1 && at(open - 2) == "::")) implicit = true;
    }
    if (implicit) out.push_back({w[i].line, w[i].col, true});
  }
  return out;
}

/* ---- modernize-use-constraints ------------------------------------------ */

/* Closing '>' of the '<' at `open`; npos if there is none. */
size_t close_angle(const std::vector<Tok> &t, size_t open) {
  int depth = 0, paren = 0;
  for (size_t i = open; i < t.size(); ++i) {
    const int k = t[i].kind;
    if (k == EDG_TOK_LPAREN || k == EDG_TOK_LBRACKET || k == EDG_TOK_LBRACE) ++paren;
    if (k == EDG_TOK_RPAREN || k == EDG_TOK_RBRACKET || k == EDG_TOK_RBRACE) --paren;
    if (paren < 0 || (paren == 0 && k == EDG_TOK_SEMI)) break;
    if (paren != 0) continue;
    if (k == EDG_TOK_LT) ++depth;
    if (k == EDG_TOK_GT && --depth == 0) return i;
    if (k == EDG_TOK_GT_GT) {
      depth -= 2;
      if (depth <= 0) return i;
    }
  }
  return std::string::npos;
}

/* Whether `enable_if_t<...>` or `enable_if<...>::type` starts at `i`; `end` is
   one past it. */
bool enable_if_at(const std::vector<Tok> &t, size_t i, size_t &end) {
  size_t k = i;
  if (k < t.size() && t[k].is_id("typename")) ++k;
  if (k < t.size() && t[k].kind == EDG_TOK_COLON_COLON) ++k;
  while (k + 1 < t.size() && t[k].kind == EDG_TOK_IDENTIFIER && t[k + 1].kind == EDG_TOK_COLON_COLON) k += 2;
  if (k + 1 >= t.size() || t[k + 1].kind != EDG_TOK_LT) return false;
  const bool alias = t[k].is_id("enable_if_t");
  if (!alias && !t[k].is_id("enable_if")) return false;
  const size_t close = close_angle(t, k + 1);
  if (close == std::string::npos) return false;
  end = close + 1;
  if (!alias) {
    if (end + 1 >= t.size() || t[end].kind != EDG_TOK_COLON_COLON || !t[end + 1].is_id("type")) return false;
    end += 2;
  }
  return true;
}

void use_constraints(const TokenPass &pass) {
  if (!pass.is_cpp || !pass.filter.is_enabled("modernize-use-constraints")) return;
  const std::vector<Tok> &t = pass.toks;
  const size_t n = t.size();
  struct Template {
    std::string signature; /* name and parameter list */
    bool definition;
    const Tok *at;
  };
  std::vector<Template> found;
  std::unordered_map<std::string, int> declarations;
  for (size_t i = 0; i + 1 < n; ++i) {
    if (!t[i].is_id("template") || t[i + 1].kind != EDG_TOK_LT) continue;
    const size_t close = close_angle(t, i + 1);
    if (close == std::string::npos || close == i + 2) continue;
    /* the last parameter: `, typename = enable_if...` or `, enable_if... = d` */
    size_t last = i + 2;
    int depth = 0;
    for (size_t k = i + 2; k < close; ++k) {
      const int kd = t[k].kind;
      if (kd == EDG_TOK_LT || kd == EDG_TOK_LPAREN || kd == EDG_TOK_LBRACE) ++depth;
      if (kd == EDG_TOK_GT || kd == EDG_TOK_RPAREN || kd == EDG_TOK_RBRACE) --depth;
      if (kd == EDG_TOK_GT_GT) depth -= 2;
      if (kd == EDG_TOK_COMMA && depth == 0) last = k + 1;
    }
    const Tok *param = nullptr;
    size_t end = 0;
    if ((t[last].is_id("typename") || t[last].is_id("class")) && last + 1 < close &&
        t[last + 1].kind == EDG_TOK_ASSIGN) {
      if (enable_if_at(t, last + 2, end)) param = &t[last];
    } else if (enable_if_at(t, last, end)) {
      while (end < close && (t[end].kind == EDG_TOK_STAR || t[end].kind == EDG_TOK_AMP)) ++end;
      if (end < n && t[end].kind == EDG_TOK_ASSIGN) param = &t[last];
    }
    /* the declaration itself */
    size_t d = close + 1;
    const Tok *ret = nullptr;
    size_t paren = std::string::npos;
    for (size_t k = d; k < n; ++k) {
      if (t[k].kind == EDG_TOK_SEMI || t[k].kind == EDG_TOK_LBRACE) break;
      if (t[k].kind == EDG_TOK_LPAREN) {
        if (k > 0 && (t[k - 1].is_id("decltype") || t[k - 1].is_id("noexcept") || t[k - 1].is_id("requires") ||
                      t[k - 1].is_id("explicit") || t[k - 1].is_id("sizeof") || t[k - 1].is_id("__attribute__"))) {
          k = find_matching(t, k);
          if (k >= n) break;
          continue;
        }
        paren = k;
        break;
      }
      size_t e = 0;
      if (ret == nullptr && enable_if_at(t, k, e)) {
        ret = &t[k];
        while (e < n && (t[e].kind == EDG_TOK_STAR || t[e].kind == EDG_TOK_AMP || t[e].kind == EDG_TOK_AMP_AMP)) ++e;
        k = e - 1;
        continue;
      }
      if (t[k].kind == EDG_TOK_LT) {
        const size_t c = close_angle(t, k);
        if (c != std::string::npos) k = c;
      }
    }
    if (paren == std::string::npos || paren == 0) continue;
    const size_t rparen = find_matching(t, paren);
    if (rparen >= n) continue;
    /* a trailing return type */
    bool definition = false;
    for (size_t k = rparen + 1; k < n; ++k) {
      if (t[k].kind == EDG_TOK_SEMI) break;
      if (t[k].kind == EDG_TOK_LBRACE || t[k].kind == EDG_TOK_COLON ||
          (t[k].kind == EDG_TOK_ASSIGN && k + 1 < n && (t[k + 1].is_id("default") || t[k + 1].is_id("delete")))) {
        definition = true;
        break;
      }
      size_t e = 0;
      if (ret == nullptr && t[k].kind == EDG_TOK_ARROW && enable_if_at(t, k + 1, e)) ret = &t[k + 1];
      if (t[k].kind == EDG_TOK_LPAREN) {
        k = find_matching(t, k);
        if (k >= n) break;
      }
    }
    /* a redeclaration repeats the header, the return type and the parameters */
    std::string signature;
    for (size_t k = i; k <= rparen; ++k) signature += t[k].text + " ";
    declarations[signature]++;
    const Tok *at = ret != nullptr ? ret : param;
    if (at != nullptr) found.push_back({signature, definition, at});
  }
  for (const Template &f : found) {
    if (f.definition && declarations[f.signature] == 1) {
      pass.report(*f.at, "modernize-use-constraints", "use C++20 requires constraints instead of enable_if");
    }
  }
}

RegisterExtension reg({{
                           {"misc-coroutine-hostile-raii", 2, false, nullptr},
                           {"misc-static-initialization-cycle", 2, false, nullptr},
                           {"misc-use-internal-linkage", 2, false, nullptr},
                           {"modernize-use-constraints", 1, false, nullptr},
                           {"modernize-use-std-bit", 2, false, nullptr},
                           {"modernize-use-std-format", 2, false, nullptr},
                           {"modernize-use-string-view", 2, false, nullptr},
                           {"modernize-use-structured-binding", 2, false, nullptr},
                           {"performance-implicit-conversion-in-loop", 2, false, nullptr},
                           {"performance-string-view-conversions", 2, false, nullptr},
                           {"performance-use-std-move", 2, false, nullptr},
                           {"readability-non-const-parameter", 2, false, nullptr},
                           {"readability-redundant-qualified-alias", 2, false, nullptr},
                           {"readability-redundant-typename", 2, false, nullptr},
                           {"readability-reference-to-constructed-temporary", 2, false, nullptr},
                           {"readability-suspicious-call-argument", 2, false, nullptr},
                           {"readability-use-anyofallof", 2, false, nullptr},
                       },
                       {"misc-use-internal-linkage"}, /* most programs' functions would be named */
                       {},
                       use_constraints,
                       nullptr});

}  // namespace
}  // namespace edgtidy

/* The `typename`s of `path` that may be dropped, for modern.inc. */
extern "C" int edgtidy_modern_typename_candidate(const char *path, int index, unsigned *line, unsigned *col,
                                                 int *needs_cxx20) {
  static std::vector<edgtidy::Typename> found;
  static std::string read;
  if (read != path) {
    read = path;
    std::string text;
    if (FILE *f = fopen(path, "rb")) {
      char buf[65536];
      size_t n;
      while ((n = fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
      fclose(f);
    }
    found = edgtidy::find_typenames(edgtidy::words_of(text));
  }
  if (index < 0 || size_t(index) >= found.size()) return 0;
  *line = found[index].line;
  *col = found[index].col;
  *needs_cxx20 = found[index].needs_cxx20;
  return 1;
}
