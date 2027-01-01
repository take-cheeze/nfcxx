/* core: see ext.h. */
#include "../tier1_checks.h"
#include "ext.h"

#include <algorithm>
#include <cctype>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <regex>
#include "textscan.h"
#include <set>

namespace edgtidy {
namespace {

/* ---- preprocessor directives, read from the text ---- */

struct Directive {
  uint32_t line = 0;
  uint32_t col = 0;      /* of the '#' */
  std::string name;      /* include, ifndef, define, endif, ... */
  std::string arg;       /* the rest, without comments, trimmed */
  uint32_t arg_col = 0;  /* of the first character of arg */
  uint32_t name_col = 0; /* of the directive name */
  std::string comment;   /* text of a trailing comment, trimmed */
};

std::string trimmed(const std::string &s) {
  size_t a = s.find_first_not_of(" \t\r\n");
  if (a == std::string::npos) return "";
  size_t b = s.find_last_not_of(" \t\r\n");
  return s.substr(a, b - a + 1);
}

std::vector<Directive> directives(const std::string &t) {
  std::vector<Directive> out;
  bool in_block = false;
  uint32_t line = 0;
  size_t i = 0;
  while (i < t.size()) {
    ++line;
    size_t end = t.find('\n', i);
    if (end == std::string::npos) end = t.size();
    size_t p = i;
    bool first = true;
    while (p < end) {
      if (in_block) {
        if (t[p] == '*' && p + 1 < end && t[p + 1] == '/') { in_block = false; ++p; }
        ++p;
        continue;
      }
      const char c = t[p];
      if (c == '/' && p + 1 < end && t[p + 1] == '*') { in_block = true; p += 2; continue; }
      if (c == '/' && p + 1 < end && t[p + 1] == '/') break;
      if (c == '"' || c == '\'') {
        for (++p; p < end && t[p] != c; ++p) {
          if (t[p] == '\\') ++p;
        }
        ++p;
        first = false;
        continue;
      }
      if (c == '#' && first) {
        Directive d;
        d.line = line;
        d.col = static_cast<uint32_t>(p - i + 1);
        size_t q = p + 1;
        while (q < end && (t[q] == ' ' || t[q] == '\t')) ++q;
        d.name_col = static_cast<uint32_t>(q - i + 1);
        while (q < end && isalpha(static_cast<unsigned char>(t[q]))) d.name += t[q++];
        while (q < end && (t[q] == ' ' || t[q] == '\t')) ++q;
        d.arg_col = static_cast<uint32_t>(q - i + 1);
        for (; q < end; ++q) {
          if (t[q] == '"') {
            const size_t c2 = t.find('"', q + 1);
            if (c2 != std::string::npos && c2 < end) {
              d.arg.append(t, q, c2 - q + 1);
              q = c2;
              continue;
            }
          }
          if (t[q] == '/' && q + 1 < end && t[q + 1] == '/') {
            d.comment = trimmed(t.substr(q + 2, end - q - 2));
            break;
          }
          if (t[q] == '/' && q + 1 < end && t[q + 1] == '*') {
            const size_t c2 = t.find("*/", q + 2);
            if (c2 == std::string::npos || c2 >= end) { in_block = true; break; }
            d.comment = trimmed(t.substr(q + 2, c2 - q - 2));
            q = c2 + 1;
            continue;
          }
          d.arg += t[q];
        }
        d.arg = trimmed(d.arg);
        out.push_back(std::move(d));
        break;
      }
      if (c != ' ' && c != '\t' && c != '\r') first = false;
      ++p;
    }
    /* A comment opened by the directive line itself stays open. */
    i = end + 1;
  }
  return out;
}

/* ---- llvm-include-order ---- */

void check_include_order(const TokenPass &pass) {
  struct Inc {
    uint32_t line, col;
    std::string file;
    bool angled, main_module;
    uint32_t arg_col;
    std::string spec; /* the name as written, with its quotes or brackets */
  };
  std::vector<Inc> incs;
  bool look_for_main = true;
  int skipping = 0; /* depth inside `#if 0` */
  for (const Directive &d : directives(pass.buf.text)) {
    if (skipping > 0) {
      if (d.name == "if" || d.name == "ifdef" || d.name == "ifndef") ++skipping;
      else if (d.name == "endif") --skipping;
      else if (skipping == 1 && (d.name == "else" || d.name == "elif")) skipping = 0;
      continue;
    }
    if (d.name == "if" && d.arg == "0") { skipping = 1; continue; }
    if (d.name != "include" || d.arg.size() < 2 || (d.arg[0] != '"' && d.arg[0] != '<')) continue;
    const bool angled = d.arg[0] == '<';
    const size_t close = d.arg.find(angled ? '>' : '"', 1);
    if (close == std::string::npos) continue;
    Inc inc{d.line, d.col, d.arg.substr(1, close - 1), angled, false, d.arg_col, d.arg.substr(0, close + 1)};
    if (look_for_main && !angled) {
      inc.main_module = true;
      look_for_main = false;
    }
    incs.push_back(std::move(inc));
  }
  auto priority = [](const Inc &i) {
    auto starts = [&](const char *p) { return i.file.compare(0, strlen(p), p) == 0; };
    if (i.main_module) return 0;
    if (starts("llvm/") || starts("llvm-c/") || starts("clang/") || starts("clang-c/")) return 2;
    if (starts("gtest/") || starts("gmock/")) return 3;
    if (i.angled || starts("isl/") || i.file == "json/json.h") return 4;
    return 1;
  };
  for (size_t begin = 0; begin < incs.size();) {
    size_t end = begin + 1;
    while (end < incs.size() && incs[end].line == incs[end - 1].line + 1) ++end;
    std::vector<size_t> order;
    for (size_t i = begin; i < end; ++i) order.push_back(i);
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
      const int pa = priority(incs[a]), pb = priority(incs[b]);
      return pa != pb ? pa < pb : incs[a].file < incs[b].file;
    });
    for (size_t i = begin; i < end; ++i) {
      if (order[i - begin] != i && incs[order[i - begin]].file != incs[i].file) {
        pass.report(incs[i].line, incs[i].col, "llvm-include-order",
                    "#includes are not sorted properly");
        /* One edit for the block: each name moves to the line it sorts to. */
        for (size_t k = i; k < end; ++k) {
          const Inc &to = incs[k], &from = incs[order[k - begin]];
          if (to.spec == from.spec) continue;
          pass.out.back().fixes.push_back(
              {pass.buf.offset_of(to.line, to.arg_col), to.spec.size(), from.spec});
        }
        break;
      }
    }
    begin = end;
  }
}

/* ---- llvm-header-guard ---- */

std::string llvm_guard_name(const std::string &path) {
  char real[PATH_MAX];
  std::string g = realpath(path.c_str(), real) != nullptr ? std::string(real) : path;
  size_t p = g.rfind("include/");
  if (p != std::string::npos) g = g.substr(p + 8);
  p = g.rfind("tools/clang/");
  if (p != std::string::npos) g = g.substr(p + 6);
  p = g.find("/llvm-project/");
  if (p != std::string::npos) g.replace(p, 14, "/llvm/");
  p = g.rfind("llvm/");
  if (p != std::string::npos) g = g.substr(p);
  for (char &c : g) {
    if (c == '/' || c == '.' || c == '-') c = '_';
  }
  if (g.compare(0, 5, "clang") == 0) g = "LLVM_" + g;
  if (g.compare(0, 5, "flang") == 0) g = "FORTRAN" + g.substr(5);
  for (char &c : g) c = static_cast<char>(toupper(static_cast<unsigned char>(c)));
  return g;
}

void check_header_guard(const TokenPass &pass) {
  if (!is_header_path(pass.buf.path)) return;
  const std::vector<Directive> ds = directives(pass.buf.text);
  auto word = [](const std::string &s) {
    size_t n = 0;
    while (n < s.size() && (isalnum(static_cast<unsigned char>(s[n])) || s[n] == '_')) ++n;
    return s.substr(0, n);
  };
  const std::string want = llvm_guard_name(pass.buf.path);
  bool guarded = false;
  for (size_t i = 0; i < ds.size() && !guarded; ++i) {
    if (ds[i].name != "ifndef") continue;
    const std::string macro = word(ds[i].arg);
    if (macro.empty()) continue;
    /* The #define of the same name and the #endif that closes this #ifndef. */
    bool defined = false;
    size_t endif = 0;
    int depth = 0;
    for (size_t j = i + 1; j < ds.size(); ++j) {
      if (ds[j].name == "define" && word(ds[j].arg) == macro) defined = true;
      if (ds[j].name == "if" || ds[j].name == "ifdef" || ds[j].name == "ifndef") ++depth;
      if (ds[j].name == "endif" && depth-- == 0) { endif = j; break; }
    }
    if (!defined) continue;
    guarded = true;
    std::string guard = macro;
    if (macro != want && macro != want + "_") {
      pass.report(ds[i].line, ds[i].arg_col, "llvm-header-guard",
                  "header guard does not follow preferred style");
      guard = want;
    }
    if (endif != 0 && !ds[endif].comment.empty() && ds[endif].comment != guard &&
        ds[endif].comment != macro) {
      pass.report(ds[endif].line, ds[endif].name_col, "llvm-header-guard",
                  "#endif for a header guard should reference the guard macro in a comment");
    }
  }
  if (guarded) return;
  /* `#if !defined(X)` + `#define X` around the file is a guard clang knows. */
  if (ds.size() >= 3 && ds[0].name == "if" && ds[0].arg.compare(0, 9, "!defined(") == 0 &&
      ds[1].name == "define" && ds.back().name == "endif" &&
      ds[0].arg.substr(9, ds[0].arg.find(')') - 9) == word(ds[1].arg)) {
    return;
  }
  pass.report(1, 1, "llvm-header-guard", "header is missing header guard");
}

/* ---- token helpers ---- */

constexpr size_t npos = static_cast<size_t>(-1);

struct Toks {
  const std::vector<Tok> &t;
  std::vector<size_t> match; /* partner of each bracket, or npos */

  explicit Toks(const std::vector<Tok> &toks) : t(toks), match(toks.size(), npos) {
    std::vector<size_t> open;
    for (size_t i = 0; i < t.size(); ++i) {
      const int k = t[i].kind;
      if (k == EDG_TOK_LPAREN || k == EDG_TOK_LBRACE || k == EDG_TOK_LBRACKET) {
        open.push_back(i);
      } else if (k == EDG_TOK_RPAREN || k == EDG_TOK_RBRACE || k == EDG_TOK_RBRACKET) {
        if (open.empty()) continue;
        match[i] = open.back();
        match[open.back()] = i;
        open.pop_back();
      }
    }
  }
  size_t size() const { return t.size(); }
  int kind(size_t i) const { return i < t.size() ? t[i].kind : EDG_TOK_EOF; }
  bool is(size_t i, const char *s) const { return i < t.size() && t[i].text == s; }
  bool id(size_t i) const { return kind(i) == EDG_TOK_IDENTIFIER; }

  /* The '>' closing the '<' at `i`, or npos if it is not a template list. */
  size_t angle(size_t i) const {
    if (kind(i) != EDG_TOK_LT) return npos;
    int depth = 0;
    for (size_t j = i; j < t.size() && j < i + 200; ++j) {
      const int k = t[j].kind;
      if (k == EDG_TOK_LT) ++depth;
      else if (k == EDG_TOK_GT) { if (--depth == 0) return j; }
      else if (k == EDG_TOK_GT_GT) { depth -= 2; if (depth <= 0) return j; }
      else if (k == EDG_TOK_LPAREN || k == EDG_TOK_LBRACKET) {
        if (match[j] == npos) return npos;
        j = match[j];
      } else if (k == EDG_TOK_SEMI || k == EDG_TOK_LBRACE || k == EDG_TOK_RBRACE ||
                 k == EDG_TOK_RPAREN) {
        return npos;
      }
    }
    return npos;
  }

  /* The arguments of the parentheses or angles opened at `open`: [from, to) pairs. */
  std::vector<std::pair<size_t, size_t>> split(size_t open, size_t close) const {
    std::vector<std::pair<size_t, size_t>> out;
    if (open == npos || close == npos || close <= open + 1) return out;
    size_t from = open + 1;
    for (size_t i = open + 1; i < close; ++i) {
      const int k = t[i].kind;
      if (k == EDG_TOK_LPAREN || k == EDG_TOK_LBRACKET || k == EDG_TOK_LBRACE) {
        if (match[i] == npos) break;
        i = match[i];
      } else if (k == EDG_TOK_LT && i > 0 && id(i - 1)) {
        const size_t c = angle(i);
        if (c != npos && c < close) i = c;
      } else if (k == EDG_TOK_COMMA) {
        out.push_back({from, i});
        from = i + 1;
      }
    }
    out.push_back({from, close});
    return out;
  }

  std::string join(size_t from, size_t to) const {
    std::string s;
    for (size_t i = from; i < to && i < t.size(); ++i) {
      s += t[i].text;
      s += ' ';
    }
    return s;
  }

  mutable std::map<std::string, bool> usings;

  bool has_using(const char *ns, const char *name) const {
    const std::string key = std::string(ns) + "::" + (name != nullptr ? name : "");
    const auto it = usings.find(key);
    if (it != usings.end()) return it->second;
    return usings[key] = find_using(ns, name);
  }

  bool find_using(const char *ns, const char *name) const {
    for (size_t i = 0; i + 2 < t.size(); ++i) {
      if (!is(i, "using")) continue;
      if (is(i + 1, "namespace") && is(i + 2, ns)) return true;
      size_t j = i + 1;
      if (kind(j) == EDG_TOK_COLON_COLON) ++j;
      if (name != nullptr && is(j, ns) && kind(j + 1) == EDG_TOK_COLON_COLON && is(j + 2, name)) {
        return true;
      }
    }
    return false;
  }

  /* `name` at `i` means `ns::name`: the start of the qualified name, or npos. */
  size_t qualified_start(size_t i, const char *ns) const {
    if (i > 0 && (kind(i - 1) == EDG_TOK_DOT || kind(i - 1) == EDG_TOK_ARROW)) return npos;
    if (i >= 2 && kind(i - 1) == EDG_TOK_COLON_COLON) {
      if (!is(i - 2, ns)) return npos;
      size_t s = i - 2;
      if (s > 0 && kind(s - 1) == EDG_TOK_COLON_COLON) {
        if (s >= 2 && id(s - 2)) return npos;
        --s;
      }
      return s;
    }
    return has_using(ns, t[i].text.c_str()) ? i : npos;
  }
};

/* Whether the braces immediately around `i` are a class body. */
bool in_class_body(const Toks &k, size_t i) {
  while (i-- > 0) {
    if ((k.kind(i) == EDG_TOK_RBRACE || k.kind(i) == EDG_TOK_RPAREN) && k.match[i] != npos) {
      i = k.match[i];
      continue;
    }
    if (k.kind(i) == EDG_TOK_LPAREN) return false;
    if (k.kind(i) != EDG_TOK_LBRACE) continue;
    while (i-- > 0) {
      const int kind = k.kind(i);
      if (k.is(i, "class") || k.is(i, "struct") || k.is(i, "union")) return true;
      if (kind == EDG_TOK_SEMI || kind == EDG_TOK_LBRACE || kind == EDG_TOK_RBRACE ||
          kind == EDG_TOK_RPAREN) {
        break;
      }
    }
    return false;
  }
  return false;
}

/* ---- llvm-prefer-isa-or-dyn-cast-in-conditionals ---- */

void check_isa_conditionals(const TokenPass &pass, const Toks &k) {
  const char *check = "llvm-prefer-isa-or-dyn-cast-in-conditionals";
  /* A call `[ns::]name[<...>](...)` starting at `i`: name token and ')' . */
  auto call = [&](size_t i, size_t &name, size_t &close) {
    if (k.kind(i) == EDG_TOK_COLON_COLON) ++i;
    while (k.id(i) && k.kind(i + 1) == EDG_TOK_COLON_COLON) i += 2;
    if (!k.id(i)) return false;
    name = i++;
    if (k.kind(i) == EDG_TOK_LT) {
      const size_t c = k.angle(i);
      if (c == npos) return false;
      i = c + 1;
    }
    if (k.kind(i) != EDG_TOK_LPAREN || k.match[i] == npos) return false;
    close = k.match[i];
    return true;
  };

  for (size_t i = 0; i < k.size(); ++i) {
    const Tok &t = k.t[i];
    const bool is_if = t.text == "if", is_while = t.text == "while", is_for = t.text == "for";
    if (!is_if && !is_while && !is_for) continue;
    size_t open = i + 1;
    if (is_if && k.is(open, "constexpr")) ++open;
    if (k.kind(open) != EDG_TOK_LPAREN || k.match[open] == npos) continue;
    const size_t close = k.match[open];
    /* The condition within the parentheses. */
    std::vector<size_t> semis;
    for (size_t j = open + 1; j < close; ++j) {
      if (k.match[j] != npos && k.match[j] > j) { j = k.match[j]; continue; }
      if (k.kind(j) == EDG_TOK_SEMI) semis.push_back(j);
    }
    size_t from = open + 1, to = close;
    if (is_for) {
      if (semis.size() != 2) continue;
      from = semis[0] + 1;
      to = semis[1];
    } else if (!semis.empty()) {
      from = semis.back() + 1;
    }
    if (from >= to) continue;
    /* `T x = cast<>()`: the variable's initializer stands for the condition. */
    bool declared = false;
    for (size_t j = from + 1; j < to; ++j) {
      if (k.match[j] != npos && k.match[j] > j) { j = k.match[j]; continue; }
      if (k.kind(j) == EDG_TOK_ASSIGN && k.id(j - 1) && j >= from + 2 &&
          (k.id(j - 2) || k.kind(j - 2) == EDG_TOK_STAR || k.kind(j - 2) == EDG_TOK_AMP ||
           k.kind(j - 2) == EDG_TOK_GT)) {
        from = j + 1;
        declared = true;
        break;
      }
      if (k.kind(j) == EDG_TOK_ASSIGN) break;
    }
    size_t name = 0, end = 0;
    if (!call(from, name, end) || end + 1 != to) continue;
    const std::string &callee = k.t[name].text;
    if (callee == "cast") {
      pass.report(k.t[name], check,
                  "cast<> in conditional will assert rather than return a null pointer");
    } else if (callee == "dyn_cast" && !declared) {
      pass.report(k.t[name], check, "return value from dyn_cast<> not used");
    }
  }

  for (size_t a = 1; a + 2 < k.size(); ++a) {
    if (k.kind(a) != EDG_TOK_AMP_AMP || !k.id(a - 1)) continue;
    const size_t lhs = a - 1;
    if (lhs > 0) {
      const std::string &p = k.t[lhs - 1].text;
      if (p != "(" && p != "=" && p != "||" && p != "," && p != "return" && p != ";" &&
          p != "{" && p != "}" && p != "?" && p != ":") {
        continue;
      }
    }
    size_t name = 0, end = 0;
    if (!call(a + 1, name, end)) continue;
    const std::string &callee = k.t[name].text;
    if (callee != "isa" && callee != "cast" && callee != "cast_or_null" && callee != "dyn_cast" &&
        callee != "dyn_cast_or_null") {
      continue;
    }
    const std::string &next = end + 1 < k.size() ? k.t[end + 1].text : std::string();
    if (next != ")" && next != ";" && next != "&&" && next != "||" && next != "," && next != "?") {
      continue;
    }
    if (end < 2 || k.t[end - 1].text != k.t[lhs].text || k.kind(end - 2) != EDG_TOK_LPAREN) continue;
    /* A local, parameter or global, not a member of the class. */
    bool declared = false;
    int depth = 0;
    for (size_t j = lhs; j-- > 1 && !declared;) {
      if (k.kind(j) == EDG_TOK_RBRACE) ++depth;
      else if (k.kind(j) == EDG_TOK_LBRACE) --depth;
      if (k.t[j].text != k.t[lhs].text) continue;
      const int b = k.kind(j - 1), n = k.kind(j + 1);
      const bool type_before = (k.id(j - 1) && k.t[j - 1].text != "return") ||
                               b == EDG_TOK_STAR || b == EDG_TOK_AMP || b == EDG_TOK_GT;
      declared = type_before && depth <= 0 && !in_class_body(k, j) &&
                 (n == EDG_TOK_COMMA || n == EDG_TOK_RPAREN || n == EDG_TOK_ASSIGN ||
                  n == EDG_TOK_SEMI || n == EDG_TOK_COLON || n == EDG_TOK_LBRACE);
    }
    if (declared) {
      pass.report(k.t[lhs], check,
                  "isa_and_nonnull<> is preferred over an explicit test for null followed by "
                  "calling isa<>");
    }
  }
}

/* ---- llvm-formatv-string ---- */

/* The contents of the adjacent string literals in [from, to), or false. */
bool literal_text(const Toks &k, size_t from, size_t to, std::string &out) {
  if (from >= to) return false;
  for (size_t i = from; i < to; ++i) {
    if (k.kind(i) != EDG_TOK_STRING) return false;
    const std::string &s = k.t[i].text;
    const size_t a = s.find('"'), b = s.rfind('"');
    if (a == std::string::npos || b <= a) return false;
    if (a > 0 && s[a - 1] == 'R') {
      const size_t p = s.find('(', a), q = s.rfind(')');
      if (p == std::string::npos || q <= p) return false;
      out += s.substr(p + 1, q - p - 1);
    } else {
      out += s.substr(a + 1, b - a - 1);
    }
  }
  return true;
}

void check_formatv(const TokenPass &pass, const Toks &k) {
  const char *check = "llvm-formatv-string";
  std::map<std::string, std::string> macros;
  bool macros_read = false;
  for (size_t i = 0; i + 1 < k.size(); ++i) {
    if (!k.is(i, "formatv") && !k.is(i, "createStringErrorV")) continue;
    size_t open = i + 1;
    if (k.kind(open) == EDG_TOK_LT) {
      const size_t c = k.angle(open);
      if (c == npos) continue;
      open = c + 1;
    }
    if (k.kind(open) != EDG_TOK_LPAREN || k.match[open] == npos) continue;
    if (k.qualified_start(i, "llvm") == npos) continue;
    const auto args = k.split(open, k.match[open]);
    if (args.empty()) continue;
    size_t f = 0;
    if (args.size() > 1 && args[0].second == args[0].first + 1 &&
        (k.is(args[0].first, "true") || k.is(args[0].first, "false"))) {
      f = 1;
    }
    std::string fmt;
    if (!literal_text(k, args[f].first, args[f].second, fmt)) {
      /* A macro standing for a literal. */
      if (args[f].second != args[f].first + 1 || !k.id(args[f].first)) continue;
      if (!macros_read) {
        macros_read = true;
        for (const Directive &d : directives(pass.buf.text)) {
          const size_t q = d.arg.find('"');
          if (d.name != "define" || q == std::string::npos || d.arg.back() != '"') continue;
          macros[trimmed(d.arg.substr(0, q))] = d.arg.substr(q + 1, d.arg.size() - q - 2);
        }
      }
      const auto m = macros.find(k.t[args[f].first].text);
      if (m == macros.end()) continue;
      fmt = m->second;
    }
    const Tok &at = k.t[args[f].first];
    const size_t given = args.size() - f - 1;
    std::set<size_t> used;
    size_t automatic = 0, highest = 0;
    bool explicit_index = false, invalid = false;
    for (size_t p = 0; p < fmt.size(); ++p) {
      if (fmt[p] != '{') continue;
      size_t n = 1;
      while (p + n < fmt.size() && fmt[p + n] == '{') ++n;
      if (n > 1) { p += (n / 2) * 2 - 1; continue; } /* escaped braces */
      int depth = 0;
      size_t q = p;
      for (; q < fmt.size(); ++q) {
        if (fmt[q] == '{') ++depth;
        else if (fmt[q] == '}' && --depth == 0) break;
      }
      if (q >= fmt.size()) break;
      std::string body = fmt.substr(p + 1, q - p - 1);
      body = trimmed(body.substr(0, body.find_first_of(",:")));
      if (body.empty()) {
        used.insert(automatic++);
      } else if (body.find_first_not_of("0123456789") == std::string::npos && body.size() < 6) {
        const size_t index = static_cast<size_t>(atoi(body.c_str()));
        used.insert(index);
        highest = std::max(highest, index + 1);
        explicit_index = true;
      } else {
        invalid = true;
      }
      p = q;
    }
    if (invalid) {
      pass.report(at, check, "invalid replacement index in format string");
      continue;
    }
    if (explicit_index && automatic > 0) {
      pass.report(at, check, "format string mixes automatic and explicit indices");
      continue;
    }
    const size_t required = explicit_index ? highest : automatic;
    if (required > given) {
      pass.report(at, check,
                  "format string requires " + std::to_string(required) + " argument" +
                      (required == 1 ? "" : "s") + ", but " + std::to_string(given) +
                      " argument" + (given == 1 ? " was" : "s were") + " provided");
      continue;
    }
    for (size_t a = 0; a < given; ++a) {
      if (!used.count(a)) {
        pass.report(k.t[args[f + 1 + a].first], check, "argument unused in format string");
      }
    }
  }
}

/* ---- llvm-type-switch-case-types ---- */

void check_type_switch(const TokenPass &pass, const Toks &k) {
  const char *check = "llvm-type-switch-case-types";
  std::set<std::string> switches; /* variables declared as a TypeSwitch */
  bool mentioned = false;
  for (size_t i = 0; i + 1 < k.size(); ++i) {
    if (!k.is(i, "TypeSwitch")) continue;
    mentioned = true;
    size_t j = i + 1;
    if (k.kind(j) == EDG_TOK_LT) {
      const size_t c = k.angle(j);
      if (c == npos) continue;
      j = c + 1;
    }
    if (k.id(j)) switches.insert(k.t[j].text);
  }
  if (!mentioned) return;
  /* Whether the chain ending before the '.' at `dot` starts at a TypeSwitch. */
  auto on_switch = [&](size_t dot) {
    size_t i = dot;
    while (i > 0) {
      --i;
      if (k.kind(i) == EDG_TOK_RPAREN && k.match[i] != npos) {
        i = k.match[i];
        continue;
      }
      if (k.kind(i) == EDG_TOK_GT || k.kind(i) == EDG_TOK_GT_GT) {
        int depth = 0;
        for (;; --i) {
          if (k.kind(i) == EDG_TOK_GT) ++depth;
          else if (k.kind(i) == EDG_TOK_GT_GT) depth += 2;
          else if (k.kind(i) == EDG_TOK_LT && --depth == 0) break;
          if (i == 0) return false;
        }
        continue;
      }
      if (!k.id(i)) return false;
      if (k.t[i].text == "TypeSwitch") return true;
      if (i > 0 && (k.kind(i - 1) == EDG_TOK_DOT || k.kind(i - 1) == EDG_TOK_ARROW)) {
        --i;
        continue;
      }
      if (k.is(i, "template") && i > 0) continue;
      return switches.count(k.t[i].text) != 0;
    }
    return false;
  };

  for (size_t i = 1; i + 2 < k.size(); ++i) {
    if (!k.is(i, "Case")) continue;
    size_t dot = i - 1;
    if (k.is(dot, "template") && dot > 0) --dot;
    if (k.kind(dot) != EDG_TOK_DOT && k.kind(dot) != EDG_TOK_ARROW) continue;
    if (k.kind(i + 1) != EDG_TOK_LT) continue;
    const size_t gt = k.angle(i + 1);
    if (gt == npos || k.split(i + 1, gt).size() != 1) continue;
    const size_t open = gt + 1;
    if (k.kind(open) != EDG_TOK_LPAREN || k.match[open] == npos) continue;
    const size_t cap = open + 1;
    if (k.kind(cap) != EDG_TOK_LBRACKET || k.match[cap] == npos) continue;
    const size_t par = k.match[cap] + 1;
    if (k.kind(par) != EDG_TOK_LPAREN || k.match[par] == npos) continue;
    const auto params = k.split(par, k.match[par]);
    if (params.size() != 1 || !on_switch(dot)) continue;

    /* The type without cv-qualifiers and namespace qualifiers. */
    auto type_of = [&](size_t from, size_t to) {
      std::vector<std::string> out;
      for (size_t j = from; j < to; ++j) {
        if (k.is(j, "const") || k.is(j, "volatile") || k.is(j, "typename")) continue;
        if (k.id(j) && k.kind(j + 1) == EDG_TOK_COLON_COLON) { ++j; continue; }
        if (k.kind(j) == EDG_TOK_COLON_COLON) continue;
        out.push_back(k.t[j].text);
      }
      return out;
    };
    std::vector<std::string> param = type_of(params[0].first, params[0].second);
    if (std::find(param.begin(), param.end(), "auto") != param.end()) {
      pass.report(k.t[i], check,
                  "lambda parameter needlessly uses 'auto', use explicit type instead");
      continue;
    }
    /* Drop the name, then one level of pointer or reference. */
    if (param.size() > 1 && k.id(params[0].second - 1)) param.pop_back();
    if (!param.empty() && (param.back() == "*" || param.back() == "&" || param.back() == "&&")) {
      param.pop_back();
    }
    if (param == type_of(i + 2, gt)) {
      pass.report(k.t[i], check, "redundant explicit template argument");
    }
  }
}

/* ---- llvm-use-ranges, llvm-use-vector-utils ---- */

}  // namespace

/* The nearest declaration of `name` before `use`, else any: 1 a raw pointer,
   2 an array, 0 something else or not found. */
static int declared_shape(const std::vector<Tok> &t, size_t use, const std::string &name) {
  const auto shape = [&](size_t j) -> int {
    if (j == 0 || j + 1 >= t.size() || t[j].text != name) return -1;
    const std::string &prev = t[j - 1].text, &next = t[j + 1].text;
    static const std::set<std::string> not_types = {"return", "else", "delete", "co_return", "case",
                                                    "goto", "throw", "co_yield"};
    const bool word = !prev.empty() && (std::isalpha(static_cast<unsigned char>(prev[0])) || prev[0] == '_') &&
                      !not_types.count(prev);
    if (!word && prev != "*" && prev != "&" && prev != "&&" && prev != ">") return -1;
    if (next != "=" && next != ";" && next != ")" && next != "," && next != ":" && next != "{" && next != "[") {
      return -1;
    }
    if (prev == "*") {
      /* `T *x` declares a pointer; `f(*x, ...)` reads through one. */
      const std::string &before = j >= 2 ? t[j - 2].text : prev;
      const bool type = before == "*" || before == ">" ||
                        (!before.empty() && (std::isalpha(static_cast<unsigned char>(before[0])) || before[0] == '_') &&
                         !not_types.count(before));
      return type ? 1 : -1;
    }
    return next == "[" ? 2 : 0;
  };
  for (size_t j = use; j-- > 1;) {
    const int s = shape(j);
    if (s >= 0) return s;
  }
  for (size_t j = use; j < t.size(); ++j) {
    const int s = shape(j);
    if (s >= 0) return s;
  }
  return 0;
}

bool plain_range(const std::vector<Tok> &t, size_t from, size_t to) {
  for (size_t i = from; i < to && i < t.size(); ++i) {
    const int k = t[i].kind;
    if (k != EDG_TOK_LPAREN && k != EDG_TOK_LBRACKET && k != EDG_TOK_ARROW) continue;
    if (i == from) {
      /* `(*x).begin()` calls operator* unless x is a pointer. */
      if (k == EDG_TOK_LPAREN && i + 2 < to && t[i + 1].text == "*" && declared_shape(t, i, t[i + 2].text) != 1) {
        return false;
      }
      continue;
    }
    const Tok &p = t[i - 1];
    const bool named = p.kind == EDG_TOK_IDENTIFIER;
    if (k == EDG_TOK_LPAREN) {
      if (named || p.kind == EDG_TOK_GT || p.kind == EDG_TOK_RPAREN || p.kind == EDG_TOK_RBRACKET) return false;
    } else if (k == EDG_TOK_LBRACKET) {
      if (!named || declared_shape(t, i - 1, p.text) == 0) return false;
    } else if (p.text != "this" && (!named || declared_shape(t, i - 1, p.text) != 1)) {
      return false;
    }
  }
  return true;
}

namespace {

void check_use_ranges(const TokenPass &pass, const Toks &k) {
  static const std::set<std::string> one = {
      "all_of", "any_of", "none_of", "for_each", "find", "find_if", "find_if_not", "fill",
      "count", "count_if", "copy", "copy_if", "replace", "remove_if", "stable_sort", "partition",
      "partition_point", "is_sorted", "min_element", "max_element", "adjacent_find", "transform",
      "unique", "binary_search", "lower_bound", "upper_bound", "accumulate", "replace_copy",
      "replace_copy_if", "uninitialized_copy"};
  static const std::set<std::string> two = {"equal", "includes", "search"};
  /* `x.begin()` or `std::begin(x)`: the tokens naming x. */
  auto range_end = [&](size_t from, size_t to, const char *member, const char *cmember) {
    if (to < from + 4 || k.kind(to - 1) != EDG_TOK_RPAREN) return std::string();
    if (k.kind(to - 2) == EDG_TOK_LPAREN && (k.is(to - 3, member) || k.is(to - 3, cmember)) &&
        (k.kind(to - 4) == EDG_TOK_DOT || k.kind(to - 4) == EDG_TOK_ARROW) && to - 4 > from) {
      return k.join(from, to - 4) + (k.kind(to - 4) == EDG_TOK_ARROW ? "->" : "");
    }
    size_t i = from;
    if (k.is(i, "std") && k.kind(i + 1) == EDG_TOK_COLON_COLON) i += 2;
    if ((k.is(i, member) || k.is(i, cmember)) && k.kind(i + 1) == EDG_TOK_LPAREN &&
        k.match[i + 1] == to - 1) {
      return k.join(i + 2, to - 1);
    }
    return std::string();
  };
  for (size_t i = 0; i + 1 < k.size(); ++i) {
    if (!k.id(i)) continue;
    const bool is_one = one.count(k.t[i].text) != 0, is_two = two.count(k.t[i].text) != 0;
    if (!is_one && !is_two) continue;
    size_t open = i + 1;
    size_t after = i; /* `(std::find)(...)` */
    if (k.kind(open) == EDG_TOK_RPAREN) after = open++;
    if (k.kind(open) != EDG_TOK_LPAREN || k.match[open] == npos) continue;
    size_t start = k.qualified_start(i, "std");
    if (start == npos) continue;
    if (after != i) {
      if (k.match[after] == npos || k.match[after] + 1 != start) continue;
      start = k.match[after];
    }
    const auto args = k.split(open, k.match[open]);
    if (args.size() < 2) continue;
    auto same_range = [&](size_t a) {
      const std::string b = range_end(args[a].first, args[a].second, "begin", "cbegin");
      if (b.empty() || b != range_end(args[a + 1].first, args[a + 1].second, "end", "cend")) return false;
      /* The object, without the trailing `.begin()` or `std::begin(`. */
      size_t from = args[a].first, to = args[a].second;
      if (k.kind(to - 3) == EDG_TOK_IDENTIFIER && (k.kind(to - 4) == EDG_TOK_DOT || k.kind(to - 4) == EDG_TOK_ARROW)) {
        to -= k.kind(to - 4) == EDG_TOK_ARROW ? 3 : 4;
      } else {
        while (from < to && k.kind(from) != EDG_TOK_LPAREN) ++from;
        ++from;
        --to;
      }
      return plain_range(pass.toks, from, to);
    };
    if (!same_range(0) || (is_two && (args.size() < 4 || !same_range(2)))) continue;
    pass.report(k.t[start], "llvm-use-ranges", "use an LLVM range-based algorithm");
  }
}

void check_vector_utils(const TokenPass &pass, const Toks &k) {
  for (size_t i = 0; i + 1 < k.size(); ++i) {
    if (!k.is(i, "to_vector")) continue;
    size_t open = i + 1;
    if (k.kind(open) == EDG_TOK_LT) {
      const size_t c = k.angle(open);
      if (c == npos) continue;
      open = c + 1;
    }
    if (k.kind(open) != EDG_TOK_LPAREN || k.match[open] == npos) continue;
    const size_t start = k.qualified_start(i, "llvm");
    const size_t close = k.match[open];
    if (start == npos || k.split(open, close).size() != 1) continue;
    size_t j = open + 1;
    if (k.is(j, "llvm") && k.kind(j + 1) == EDG_TOK_COLON_COLON) j += 2;
    const bool map = k.is(j, "map_range"), filter = k.is(j, "make_filter_range");
    if ((!map && !filter) || k.kind(j + 1) != EDG_TOK_LPAREN || k.match[j + 1] != close - 1 ||
        k.qualified_start(j, "llvm") == npos || k.split(j + 1, close - 1).size() != 2) {
      continue;
    }
    pass.report(k.t[start], "llvm-use-vector-utils",
                map ? "use 'map_to_vector'" : "use 'filter_to_vector'");
  }
}

/* ---- portability-simd-intrinsics ---- */

/* The x86 intrinsics with a std::experimental::simd counterpart; default options
   name no replacement. */
void check_simd(const TokenPass &pass, const Toks &k) {
  for (size_t i = 0; i + 1 < k.size(); ++i) {
    if (!k.id(i) || k.kind(i + 1) != EDG_TOK_LPAREN) continue;
    const std::string &name = k.t[i].text;
    size_t rest = 0;
    for (const char *p : {"_mm_", "_mm256_", "_mm512_"}) {
      if (name.compare(0, strlen(p), p) == 0) rest = strlen(p);
    }
    if (rest == 0) continue;
    const std::string op = name.substr(rest, 4);
    if (op != "max_" && op != "min_" && op != "add_" && op != "sub_" && op != "mul_") continue;
    size_t start = i;
    if (i > 0 && k.kind(i - 1) == EDG_TOK_COLON_COLON) {
      if (i > 1 && k.id(i - 2)) continue;
      start = i - 1;
    }
    /* A declaration has the return type before it. */
    if (start > 0 && (k.kind(start - 1) == EDG_TOK_DOT || k.kind(start - 1) == EDG_TOK_ARROW ||
                      (k.id(start - 1) && !k.is(start - 1, "return")))) {
      continue;
    }
    std::string message = "'" + name + "' is a non-portable x86_64 intrinsic function";
    if (option_bool("portability-simd-intrinsics", "Suggest", false)) {
      std::string std_name = option_string("portability-simd-intrinsics", "Std", "");
      if (std_name.empty()) std_name = edg_tidy_cxx_year >= 2020 ? "std" : "std::experimental";
      std_name += "::simd";
      const std::string by = op == "add_"   ? "operator+ on " + std_name + " objects"
                             : op == "sub_" ? "operator- on " + std_name + " objects"
                             : op == "mul_" ? "operator* on " + std_name + " objects"
                                            : std_name + "::" + op.substr(0, 3);
      message = "'" + name + "' can be replaced by " + by;
    }
    pass.report(k.t[start], "portability-simd-intrinsics", message);
  }
}

/* ---- cppcoreguidelines-missing-std-forward,
        cppcoreguidelines-rvalue-reference-param-not-moved ---- */

struct Param {
  size_t at = 0;          /* the name, or the token after the type if unnamed */
  std::string name;
  bool forwarding = false;
  bool moveable = false;  /* a non-const rvalue reference */
  bool dependent = false; /* a template parameter's type, not deduced */
};

struct Function {
  std::vector<Param> params;
  size_t from = 0, to = 0; /* parameter list's ')' to the body's '}' */
};

/* The '{' of the body after the parameter list closed at `close`, or npos. */
size_t body_of(const Toks &k, size_t close) {
  size_t i = close + 1;
  bool initializers = false;
  while (i < k.size()) {
    const int kind = k.kind(i);
    if (kind == EDG_TOK_LBRACE) {
      /* `member{...}` in an initializer list is not the body. */
      if (initializers && (k.id(i - 1) || k.kind(i - 1) == EDG_TOK_GT) && k.match[i] != npos) {
        i = k.match[i] + 1;
        continue;
      }
      return i;
    }
    if (kind == EDG_TOK_LPAREN || kind == EDG_TOK_LBRACKET) {
      if (k.match[i] == npos) return npos;
      i = k.match[i] + 1;
      continue;
    }
    if (kind == EDG_TOK_COLON) initializers = true;
    else if (kind == EDG_TOK_SEMI || kind == EDG_TOK_RBRACE || kind == EDG_TOK_ASSIGN ||
             kind == EDG_TOK_RPAREN || (!initializers && kind == EDG_TOK_COMMA)) {
      return npos;
    } else if (kind == EDG_TOK_LT) {
      const size_t c = k.angle(i);
      if (c != npos) i = c;
    }
    ++i;
  }
  return npos;
}

std::vector<Function> functions_with_rvalue_params(const Toks &k) {
  std::vector<Function> out;
  /* The template type parameters in force for the declarator that follows. */
  std::vector<std::set<std::string>> heads;
  std::vector<std::pair<size_t, std::string>> classes; /* closing brace, name */
  std::map<size_t, std::set<std::string>> class_params; /* by closing brace */
  auto type_params = [&](size_t lt, size_t gt) {
    std::set<std::string> names;
    for (const auto &a : k.split(lt, gt)) {
      size_t eq = a.first;
      while (eq < a.second && k.kind(eq) != EDG_TOK_ASSIGN) ++eq;
      bool type = false;
      for (size_t j = a.first; j < eq; ++j) type |= k.is(j, "typename") || k.is(j, "class");
      /* `Concept T` */
      if (!type && eq == a.first + 2 && k.id(a.first) && !k.is(a.first, "int") &&
          !k.is(a.first, "auto") && !k.is(a.first, "bool")) {
        type = true;
      }
      if (type && eq > a.first && k.id(eq - 1)) names.insert(k.t[eq - 1].text);
    }
    return names;
  };

  for (size_t i = 0; i < k.size(); ++i) {
    while (!classes.empty() && i > classes.back().first) classes.pop_back();
    if (k.is(i, "template") && k.kind(i + 1) == EDG_TOK_LT) {
      const size_t gt = k.angle(i + 1);
      if (gt == npos) continue;
      heads.push_back(type_params(i + 1, gt));
      i = gt;
      continue;
    }
    if ((k.is(i, "class") || k.is(i, "struct")) && k.id(i + 1)) {
      for (size_t j = i + 2; j < k.size(); ++j) {
        const int kind = k.kind(j);
        if (kind == EDG_TOK_LBRACE) {
          if (k.match[j] != npos) {
            classes.push_back({k.match[j], k.t[i + 1].text});
            if (!heads.empty()) class_params[k.match[j]] = heads.back();
          }
          heads.clear();
          i = j;
          break;
        }
        if (kind == EDG_TOK_SEMI || kind == EDG_TOK_RPAREN || kind == EDG_TOK_LPAREN ||
            kind == EDG_TOK_ASSIGN) {
          break;
        }
      }
      continue;
    }
    if (k.kind(i) == EDG_TOK_SEMI || k.kind(i) == EDG_TOK_LBRACE || k.kind(i) == EDG_TOK_RBRACE) {
      heads.clear();
      continue;
    }
    if (k.kind(i) != EDG_TOK_LPAREN || k.match[i] == npos || i == 0) continue;

    /* What the parentheses belong to. */
    const size_t p = i - 1;
    std::string fname;
    bool lambda = false, assign = false;
    if (k.id(p)) {
      fname = k.t[p].text;
      if (fname == "if" || fname == "for" || fname == "while" || fname == "switch" ||
          fname == "catch" || fname == "decltype" || fname == "sizeof" || fname == "noexcept" ||
          fname == "return" || fname == "requires" || fname == "static_assert") {
        continue;
      }
    } else if (k.kind(p) == EDG_TOK_RBRACKET && k.match[p] != npos) {
      lambda = true;
    } else if (p >= 1 && k.is(p - 1, "operator")) {
      assign = k.kind(p) == EDG_TOK_ASSIGN;
      fname = "operator";
    } else if (k.kind(p) == EDG_TOK_GT && p >= 1) {
      /* `[]<class T>(...)` or `name<...>(...)`. */
      int depth = 0;
      size_t j = p;
      for (;; --j) {
        if (k.kind(j) == EDG_TOK_GT) ++depth;
        else if (k.kind(j) == EDG_TOK_LT && --depth == 0) break;
        if (j == 0) break;
      }
      if (j > 0 && k.kind(j - 1) == EDG_TOK_RBRACKET) {
        lambda = true;
        heads.push_back(type_params(j, p));
      } else {
        continue;
      }
    } else {
      continue;
    }
    const size_t close = k.match[i];
    const size_t body = body_of(k, close);
    if (body == npos || k.match[body] == npos) continue;

    std::set<std::string> own = heads.empty() ? std::set<std::string>() : heads.back();
    /* `A<T>::f`: the parameters of the head belong to the class. */
    if (!lambda && p >= 3 && k.kind(p - 1) == EDG_TOK_COLON_COLON && k.kind(p - 2) == EDG_TOK_GT) {
      for (size_t j = p - 2; j > 0 && k.kind(j) != EDG_TOK_LT; --j) own.erase(k.t[j].text);
    }

    Function f;
    f.from = close;
    f.to = k.match[body];
    const auto params = k.split(i, close);
    for (size_t n = 0; n < params.size(); ++n) {
      const size_t a = params[n].first;
      size_t b = params[n].second;
      for (size_t j = a; j < b; ++j) {
        if (k.kind(j) == EDG_TOK_ASSIGN) { b = j; break; }
      }
      /* The declarator's `&&`, outside template arguments. */
      size_t amp = npos;
      bool constant = false;
      for (size_t j = a; j < b; ++j) {
        const int kind = k.kind(j);
        if (kind == EDG_TOK_LT) {
          const size_t c = k.angle(j);
          if (c != npos && c < b) { j = c; continue; }
        }
        if (kind == EDG_TOK_AMP_AMP) { amp = j; break; }
        if (kind == EDG_TOK_STAR) constant = false;
        if (k.is(j, "const")) constant = true;
        if (k.is(j, "decltype") && k.match[j + 1] != npos) j = k.match[j + 1];
      }
      if (amp == npos) continue;
      Param pm;
      size_t j = amp + 1;
      if (k.kind(j) == EDG_TOK_ELLIPSIS) ++j;
      if (j < b && k.id(j)) pm.name = k.t[j].text;
      pm.at = j;
      /* `T &&x`, `auto &&x` */
      const bool bare = amp == a + 1 && k.id(a);
      pm.forwarding = bare && own.count(k.t[a].text) != 0;
      bool deduced_auto = false;
      for (size_t q = a; q < amp; ++q) deduced_auto |= k.is(q, "auto");
      pm.moveable = !constant && !pm.forwarding && !deduced_auto;
      for (size_t q = a; q < amp; ++q) {
        pm.dependent |= own.count(k.t[q].text) != 0;
        for (const auto &c : classes) pm.dependent |= class_params[c.first].count(k.t[q].text) != 0;
      }
      /* Move constructors and move assignment are left alone. */
      if (pm.moveable && !lambda) {
        std::string cls;
        if (p >= 2 && k.kind(p - 1) == EDG_TOK_COLON_COLON && k.id(p - 2)) cls = k.t[p - 2].text;
        else if (!classes.empty()) cls = classes.back().second;
        if (assign && p >= 3 && k.kind(p - 2) == EDG_TOK_COLON_COLON && k.id(p - 3)) {
          cls = k.t[p - 3].text;
        }
        size_t t = amp;
        while (t > a && !k.id(t - 1)) --t;
        const std::string type = t > a ? k.t[t - 1].text : std::string();
        bool rest_defaulted = true;
        for (size_t m = 1; m < params.size(); ++m) {
          bool has = false;
          for (size_t q = params[m].first; q < params[m].second; ++q) {
            has |= k.kind(q) == EDG_TOK_ASSIGN;
          }
          rest_defaulted &= has;
        }
        if (n == 0 && rest_defaulted && !cls.empty() && type == cls && (assign || fname == cls)) {
          pm.moveable = false;
        }
      }
      f.params.push_back(std::move(pm));
    }
    if (!f.params.empty()) out.push_back(std::move(f));
    heads.clear();
  }
  return out;
}

/* Whether `std::fn(name)` or `std::fn<...>(name)` is evaluated in (from, to). */
bool passed_to(const Toks &k, size_t from, size_t to, const std::string &function,
               const std::string &name, bool partial = false) {
  /* `::ns::fn` */
  const size_t colon = function.rfind("::");
  const std::string fn = colon == std::string::npos ? function : function.substr(colon + 2);
  std::string ns = colon == std::string::npos ? "" : function.substr(0, colon);
  const size_t outer = ns.rfind("::");
  if (outer != std::string::npos) ns = ns.substr(outer + 2);
  for (size_t i = from; i < to; ++i) {
    if (k.is(i, "decltype") || k.is(i, "sizeof") || k.is(i, "noexcept")) {
      if (k.kind(i + 1) == EDG_TOK_LPAREN && k.match[i + 1] != npos) i = k.match[i + 1];
      continue;
    }
    if (!k.is(i, fn.c_str()) || k.qualified_start(i, ns.c_str()) == npos) continue;
    size_t open = i + 1;
    if (k.kind(open) == EDG_TOK_LT) {
      const size_t c = k.angle(open);
      if (c == npos) continue;
      open = c + 1;
    }
    if (k.kind(open) != EDG_TOK_LPAREN || k.match[open] == npos) continue;
    size_t a = open + 1, b = k.match[open];
    while (a < b && k.kind(a) == EDG_TOK_LPAREN && k.match[a] == b - 1) ++a, --b;
    if (b == a + 1 && k.t[a].text == name) return true;
    /* A part of it: `name.a`, `name->a`, `name[0]`. */
    if (partial && b > a + 1 && k.t[a].text == name &&
        (k.kind(a + 1) == EDG_TOK_DOT || k.kind(a + 1) == EDG_TOK_ARROW ||
         k.kind(a + 1) == EDG_TOK_LBRACKET)) return true;
  }
  return false;
}

void check_rvalue_params(const TokenPass &pass, const Toks &k) {
  const bool forward = pass.filter.is_enabled("cppcoreguidelines-missing-std-forward");
  const bool moved = pass.filter.is_enabled("cppcoreguidelines-rvalue-reference-param-not-moved");
  const char *const check = "cppcoreguidelines-rvalue-reference-param-not-moved";
  const bool partial = option_bool(check, "AllowPartialMove", false);
  const bool unnamed_ok = option_bool(check, "IgnoreUnnamedParams", false);
  const bool implicit_ok = option_bool(check, "AllowImplicitMove", false);
  const bool non_deduced_ok = option_bool(check, "IgnoreNonDeducedTemplateTypes", false);
  const std::string move_fn = option_string(check, "MoveFunction", "::std::move");
  const std::string forward_fn =
      option_string("cppcoreguidelines-missing-std-forward", "ForwardFunction", "::std::forward");
  const auto returned = [&](const Function &f, const std::string &name) {
    for (size_t i = f.from; i + 2 < f.to; ++i) {
      if (k.is(i, "return") && k.t[i + 1].text == name && k.kind(i + 2) == EDG_TOK_SEMI) return true;
    }
    return false;
  };
  for (const Function &f : functions_with_rvalue_params(k)) {
    for (const Param &p : f.params) {
      if (forward && p.forwarding && !p.name.empty() &&
          !passed_to(k, f.from, f.to, forward_fn, p.name)) {
        pass.report(k.t[p.at], "cppcoreguidelines-missing-std-forward",
                    "forwarding reference parameter '" + p.name +
                        "' is never forwarded inside the function body");
      }
      if (moved && p.moveable && !(unnamed_ok && p.name.empty()) &&
          !(non_deduced_ok && p.dependent) && !(implicit_ok && !p.name.empty() && returned(f, p.name)) &&
          (p.name.empty() || !passed_to(k, f.from, f.to, move_fn, p.name, partial))) {
        pass.report(k.t[p.at], "cppcoreguidelines-rvalue-reference-param-not-moved",
                    "rvalue reference parameter '" + p.name +
                        "' is never moved from inside the function body");
      }
    }
  }
}

void token_checks(const TokenPass &pass) {
  auto on = [&](const char *name) { return pass.filter.is_enabled(name); };
  if (on("llvm-header-guard")) check_header_guard(pass);
  if (on("llvm-include-order")) check_include_order(pass);
  const Toks k(pass.toks);
  if (on("portability-simd-intrinsics")) check_simd(pass, k);
  if (!pass.is_cpp) return;
  if (on("llvm-prefer-isa-or-dyn-cast-in-conditionals")) check_isa_conditionals(pass, k);
  if (on("llvm-formatv-string")) check_formatv(pass, k);
  if (on("llvm-type-switch-case-types")) check_type_switch(pass, k);
  if (on("llvm-use-ranges")) check_use_ranges(pass, k);
  if (on("llvm-use-vector-utils")) check_vector_utils(pass, k);
  if (on("cppcoreguidelines-missing-std-forward") ||
      on("cppcoreguidelines-rvalue-reference-param-not-moved")) {
    check_rvalue_params(pass, k);
  }
}

/* ---- semantic diagnostics (ext/core.inc) ---- */

bool post(const SourceBuffer &buf, size_t at, const char *entity, Diagnostic &d) {
  /* `static_cast<T>(x)` and `T(x)` start with a name. */
  if (d.check == "cppcoreguidelines-pro-type-cstyle-cast") return at < buf.text.size() && buf.text[at] == '(';
  const std::string &t = buf.text;
  auto is_word = [](char c) { return isalnum(static_cast<unsigned char>(c)) || c == '_'; };
  auto move_to = [&](size_t to) {
    const size_t start = t.rfind('\n', to);
    d.line = 1 + static_cast<uint32_t>(std::count(t.begin(), t.begin() + to, '\n'));
    d.col = static_cast<uint32_t>(to - (start == std::string::npos ? 0 : start + 1) + 1);
  };
  /* The declaration's text before the name. */
  auto head = [&] {
    size_t s = at == 0 ? std::string::npos : t.find_last_of(";{}(", at - 1);
    if (s != std::string::npos && s > 0 && t[s] == '(') {
      s = t.find_last_of(";{}", at - 1);
    }
    return t.substr(s == std::string::npos ? 0 : s + 1, at - (s == std::string::npos ? 0 : s + 1));
  };
  /* clang's matchers do not see through `using llvm::X;`. */
  auto by_using = [&](const char *name) {
    if (t.find(std::string("llvm::") + name) == std::string::npos) return false;
    return std::regex_search(t.substr(0, at),
                             std::regex(std::string("\\busing\\s+(::)?llvm::") + name + "\\s*;"));
  };
  if (d.check == "llvm-twine-local") {
    const std::string h = head();
    if (has_word(h, "decltype")) return false;
    if (by_using("Twine") && h.find("llvm::Twine") == std::string::npos && !has_word(h, "auto")) {
      return false;
    }
  } else if (d.check == "llvm-prefer-register-over-unsigned") {
    if (by_using("Register")) return false;
    size_t i = at;
    while (i < t.size() && is_word(t[i])) ++i;
    while (i < t.size() && isspace(static_cast<unsigned char>(t[i]))) ++i;
    if (i < t.size() && t[i] == '{') return false;
  } else if (d.check == "cppcoreguidelines-pro-bounds-avoid-unchecked-container-access") {
    unsigned line = 0, col = 0;
    if (t[at] != '[' && entity != nullptr && sscanf(entity, "%u:%u", &line, &col) == 2 && line > 0) {
      d.line = line;
      d.col = col;
    }
  } else if (d.check == "llvm-prefer-static-over-anonymous-namespace") {
    /* clang-tidy passes over a declaration that starts in a macro.  Its first
       word is past the directives and comments before it. */
    const std::string before = head();
    size_t p = 0;
    for (;;) {
      p = before.find_first_not_of(" \t\r\n", p);
      if (p == std::string::npos) break;
      if (before.compare(p, 2, "/*") == 0) {
        p = before.find("*/", p + 2);
        if (p != std::string::npos) p += 2;
      } else if (before.compare(p, 2, "//") == 0 || before[p] == '#') {
        p = before.find('\n', p);
        while (p != std::string::npos && before[p - 1] == '\\') p = before.find('\n', p + 1);
      } else {
        break;
      }
      if (p == std::string::npos) break;
    }
    if (p != std::string::npos) {
      size_t q = p;
      while (q < before.size() && (isalnum((unsigned char)before[q]) || before[q] == '_')) ++q;
      if (q > p && defines_macro(t, std::string_view(before).substr(p, q - p))) {
        return false;
      }
    }
    if (has_word(head(), "static") && entity != nullptr) {
      d.message = std::string("place static function '") + entity +
                  "' outside of an anonymous namespace";
    }
    const size_t op = d.message.find("'operator'");
    if (op != std::string::npos) {
      size_t paren = t.find('(', at);
      if (paren == at + 8) paren = t.find('(', paren + 1); /* operator() */
      if (paren != std::string::npos) d.message.replace(op, 10, "'" + t.substr(at, paren - at) + "'");
    }
  } else if (d.check == "cppcoreguidelines-misleading-capture-default-by-value") {
    const size_t close = t.find(']', at), eq = t.find('=', at);
    if (close == std::string::npos || eq == std::string::npos || eq > close) return false;
    if (has_word(std::string_view(t).substr(at, close - at), "this")) {
      d.message.replace(d.message.find("implicitly capture"), 18, "capture");
    }
    move_to(eq);
  } else if (d.check == "cppcoreguidelines-interfaces-global-init") {
    /* The initializer: from the name to the end of this declarator. */
    size_t i = at;
    while (i < t.size() && is_word(t[i])) ++i;
    int depth = 0;
    bool initializer = false;
    for (; i < t.size(); ++i) {
      const char c = t[i];
      if (c == '"' || c == '\'') {
        for (++i; i < t.size() && t[i] != c; ++i) {
          if (t[i] == '\\') ++i;
        }
        continue;
      }
      if (c == '(' || c == '{' || c == '[') {
        initializer |= c != '[';
        ++depth;
      } else if (c == ')' || c == '}' || c == ']') {
        --depth;
      } else if (depth <= 0 && (c == ';' || c == ',')) {
        break;
      } else if (c == '=') {
        initializer = true;
      }
      if (!initializer || !is_word(c) || isdigit(static_cast<unsigned char>(c))) continue;
      size_t e = i;
      while (e < t.size() && is_word(t[e])) ++e;
      const std::string name = t.substr(i, e - i);
      const bool member = (i > 0 && t[i - 1] == '.') || (i > 1 && t[i - 1] == '>' && t[i - 2] == '-');
      if (!member && entity != nullptr &&
          std::string(entity).find("," + name + ",") != std::string::npos) {
        d.message = "initializing non-local variable with non-const expression depending on "
                    "uninitialized non-local variable '" + name + "'";
        return true;
      }
      i = e - 1;
    }
    return false;
  }
  return true;
}

RegisterExtension reg({
    {{"llvm-header-guard", 1, false, nullptr},
     {"llvm-include-order", 1, false, nullptr},
     {"llvm-prefer-isa-or-dyn-cast-in-conditionals", 1, false, nullptr},
     {"llvm-formatv-string", 1, false, nullptr},
     {"llvm-type-switch-case-types", 1, false, nullptr},
     {"llvm-use-ranges", 1, false, nullptr},
     {"llvm-use-vector-utils", 1, false, nullptr},
     {"cppcoreguidelines-missing-std-forward", 1, false, nullptr},
     {"cppcoreguidelines-rvalue-reference-param-not-moved", 1, false, nullptr},
     {"portability-simd-intrinsics", 1, false, nullptr},
     {"llvm-twine-local", 2, false, nullptr},
     {"llvm-prefer-register-over-unsigned", 2, false, nullptr},
     {"llvm-prefer-static-over-anonymous-namespace", 2, false, nullptr},
     {"llvm-redundant-casting", 2, false, nullptr},
     {"llvm-use-new-mlir-op-builder", 2, false, nullptr},
     {"cppcoreguidelines-pro-bounds-avoid-unchecked-container-access", 2, false, nullptr},
     {"cppcoreguidelines-misleading-capture-default-by-value", 2, false, nullptr},
     {"cppcoreguidelines-interfaces-global-init", 2, false, nullptr},
     {"cppcoreguidelines-prefer-member-initializer", 2, false, nullptr},
     {"cppcoreguidelines-pro-type-cstyle-cast", 2, false, nullptr},
     {"cert-err33-c", 2, false, nullptr}},
    {"llvm-header-guard", "llvm-include-order", "llvm-prefer-static-over-anonymous-namespace",
     "cppcoreguidelines-pro-bounds-avoid-unchecked-container-access"},
    {},
    token_checks,
    post});

}  // namespace
}  // namespace edgtidy
